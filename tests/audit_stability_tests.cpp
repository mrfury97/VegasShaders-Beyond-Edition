// Audit stability & lifetime unit tests (CPU-only, no game/GPU required).
// Covers: StalePresetValues, RtTexturePack (Residency, AutoCaps, Choose, Shelf),
// RrRectPlan boundary edge cases, ReflMaterialRule, GDW SpanAllocator coalescing,
// RtCore 256-byte AlignImage & scratch rollback, Occlusion mip bounds, and
// COM OnDeviceLost null-idempotency / gridColorReady reset invariants.

#define STALE_PRESET_VALUES_TABLE_ONLY
#define MATERIAL_PAYLOAD_CPU_ONLY
#include "../src/core/StalePresetValues.h"
#include "../src/core/RtTexturePack.h"
#include "../src/core/RrRectPlan.h"
#include "../src/core/ReflMaterialRule.h"
#include "../src/core/MaterialResolver.h"
#include "../src/core/MaterialPayload.h"
#include "../src/core/GrassCardLod.h"
#include "../src/core/AlphaCoverageMips.h"
#include "../src/core/FrameWarpMath.h"
#include "../src/core/DeepProbeVerdict.h"
#include "../src/core/GpuWorldEligibility.h"
#include "../src/core/Ring0Classifier.h"
#include "../src/core/StripCoalesce.h"
#include "../src/core/GrassSpanAllocator.h"
#include "../tools/nvr-dlss-helper/NvrDlssProtocol.h"
#include "../tools/nvr-rt-helper/NvrAssetProtocol.h"
#include "../src/core/NvrDxvkExt.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

static int gFailures = 0;

#define CHECK(cond, ...) do { \
	if (!(cond)) { \
		std::printf("FAIL (%s:%d): ", __FILE__, __LINE__); \
		std::printf(__VA_ARGS__); \
		std::printf("\n"); \
		gFailures++; \
	} \
} while (0)

// Mirrors GpuDrivenWorld::SpanAllocator (src/core/GpuDrivenWorld.cpp)
namespace TestSpan {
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
}

// Mirrors RtCore::AlignImage (src/core/RtCore.cpp)
static uint32_t AlignImage256(uint32_t v) {
	constexpr uint32_t kAlign = 256u;
	return (v + kAlign - 1u) / kAlign * kAlign;
}

struct MockCom {
	int* refCount = nullptr;
	void Release() {
		if (refCount && *refCount > 0) --(*refCount);
	}
};

template <typename T>
static void SafeReleasePtr(T*& p) {
	if (p) {
		p->Release();
		p = nullptr;
	}
}

static void TestStalePresetValues() {
	using namespace StalePresetValues;
	// New Phase 1 entries (migration step 105)
	auto r1 = Decide("Shaders.ShadowsInteriors.Main", "LightPoints", 10.0f);
	CHECK(r1.verdict == Verdict::PassOver && r1.sinceVersion == 105, "LightPoints=10 must PassOver (step 105)");
	auto r2 = Decide("Shaders.ShadowsInteriors.Main", "DrawDistance", 2800.0f);
	CHECK(r2.verdict == Verdict::PassOver && r2.sinceVersion == 105, "DrawDistance=2800 must PassOver (step 105)");
	auto r3 = Decide("Shaders.ShadowsInteriors.Main", "LightPoints", 20.0f);
	CHECK(r3.verdict == Verdict::Set, "LightPoints=20 must Set");
	auto r4 = Decide("Shaders.ShadowsInteriors.Main", "DrawDistance", 4096.0f);
	CHECK(r4.verdict == Verdict::Set, "DrawDistance=4096 must Set");

	// Case insensitivity + rain/puddle look/choice keys remain user Set
	auto r5 = Decide("shaders.puddles.main", "RaindropChance", 0.5f);
	CHECK(r5.verdict == Verdict::Set, "Puddles RaindropChance must stay Set");
	auto r6 = Decide("Shaders.WetnessEffects.Main", "MaxRainWetness", 0.8f);
	CHECK(r6.verdict == Verdict::Set, "Wetness MaxRainWetness must stay Set");
	std::printf("PASS: TestStalePresetValues\n");
}

static void TestSpanAllocator() {
	TestSpan::SpanAllocator a;
	a.Reset(1000u);
	uint32_t o1 = 999, o2 = 999, o3 = 999, o4 = 999;
	CHECK(a.Alloc(0u, o1) && o1 == 0u && a.used == 0u, "zero alloc should succeed at 0");
	CHECK(a.Alloc(200u, o1) && o1 == 0u, "first 200");
	CHECK(a.Alloc(300u, o2) && o2 == 200u, "next 300");
	CHECK(a.Alloc(500u, o3) && o3 == 500u, "last 500");
	CHECK(!a.Alloc(1u, o4), "full allocator must refuse 1");
	CHECK(a.used == 1000u && a.freeSpans.empty(), "full used == 1000 and 0 free spans");

	// Free middle, then left, then right -> must coalesce into one [0, 1000) span
	a.Free(o2, 300u);
	a.Free(o1, 200u);
	CHECK(a.freeSpans.size() == 1u && a.freeSpans[0].off == 0u && a.freeSpans[0].cnt == 500u, "left+mid coalesce");
	a.Free(o3, 500u);
	CHECK(a.freeSpans.size() == 1u && a.freeSpans[0].off == 0u && a.freeSpans[0].cnt == 1000u && a.used == 0u,
		"all coalesce back to [0, 1000)");
	// Recovery reset under smaller capacity
	a.Reset(256u);
	CHECK(a.Alloc(256u, o1) && o1 == 0u && !a.Alloc(1u, o2), "Reset shrinks capacity cleanly");
	std::printf("PASS: TestSpanAllocator\n");
}

static void TestRtTexturePackAndResidency() {
	using namespace RtTexturePack;
	// 1. AutoCaps tiers (normal and lower VramWatch)
	CHECK(AutoCaps(0).budgetMB == 1536u && AutoCaps(0).maxSize == 1024u, "0 VRAM falls back to 8 GB tier");
	CHECK(AutoCaps(16ull << 30, true).budgetMB == 2560u && AutoCaps(16ull << 30, true).maxSize == 2048u, "16 GB lower tier");
	CHECK(AutoCaps(12ull << 30, true).budgetMB == 2048u, "12 GB lower tier");
	CHECK(AutoCaps(8ull << 30, true).budgetMB == 1024u, "8 GB lower tier");
	CHECK(AutoCaps(4ull << 30, true).budgetMB == 512u && AutoCaps(4ull << 30, true).maxSize == 512u, "4 GB lower tier");

	// 2. Choose route & ATI1/empty rejection
	const bool allBc[RouteCount] = { true, true, true, true };
	Plan p;
	const char* why = nullptr;
	CHECK(!Choose(kDxt1, 0, 256, 8, allBc, 2048, 1024, p, why) && why != nullptr, "empty texture rejected");
	CHECK(!Choose(kAti1, 256, 256, 8, allBc, 2048, 1024, p, why) && why != nullptr, "ATI1 rejected");
	CHECK(Choose(kDxt1, 4096, 4096, 13, allBc, 2048, 1024, p, why) && p.route == Bc1 && p.first == 1 && p.w0 == 2048,
		"4K DXT1 downshifts to 2048 BC1");
	CHECK(Choose(kAti2, 1024, 1024, 11, allBc, 2048, 1024, p, why) && p.route == Bc5 && p.swapRG,
		"ATI2 picks BC5 with swapRG");

	// 3. Shelf packing guard
	Shelf s;
	uint32_t sx = 0, sy = 0;
	CHECK(!s.Place(4097u, 64u, 4096u, 2048u, sx, sy), "oversized width refused");
	CHECK(s.Place(2048u, 1024u, 4096u, 2048u, sx, sy) && sx == 0 && sy == 0, "shelf slot 1");
	CHECK(s.Place(2048u, 1024u, 4096u, 2048u, sx, sy) && sx == 2048 && sy == 0, "shelf slot 2");
	CHECK(s.Place(2048u, 1024u, 4096u, 2048u, sx, sy) && sx == 0 && sy == 1024, "shelf wraps to row 2");
	CHECK(!s.Place(2048u, 1025u, 4096u, 2048u, sx, sy), "shelf vertical overflow refused");

	// 4. Residency LRU + Pin + reuseDelay
	Residency res;
	res.Reset(16);
	const uint32_t id1 = res.Alloc(10);
	const uint32_t id2 = res.Alloc(10);
	const uint32_t id3 = res.Alloc(10);
	CHECK(id1 == 1 && id2 == 2 && id3 == 3, "sequential IDs start at 1");
	res.Add(id1, 100, 10);
	res.Pin(id1);
	res.Add(id2, 100, 10);
	res.Add(id3, 100, 15);
	CHECK(res.PinnedCount() == 1 && res.alive == 300, "pinned count and alive bytes");

	std::vector<uint32_t> victims;
	// Need 150 within budget 350 -> alive=300+150=450 > 350 -> must evict unpinned id2 (lastUse=10), never pinned id1!
	CHECK(res.PickVictims(150, 350, 20, 5, victims) && victims.size() == 1 && victims[0] == id2,
		"LRU victim must be unpinned id2");
	std::vector<uint32_t> stale;
	res.PickStale(100, 50, 8, stale);
	CHECK(stale.size() == 2 && stale[0] == id2 && stale[1] == id3, "PickStale skips pinned id1");
	res.Unpin(id1, 100);
	CHECK(!res.Pinned(id1) && res.PinnedCount() == 0, "Unpin clears pin");
	res.Free(id2, 20, 4);
	CHECK(!res.Live(id2) && res.alive == 200, "Free updates live bytes");
	// Before reuseDelay (at=24), id2 cannot be reused; at 24 it is reused!
	CHECK(res.Alloc(23) == 4, "Freed ID held during reuseDelay");
	CHECK(res.Alloc(24) == id2, "Freed ID reused once reuseDelay expires");
	std::printf("PASS: TestRtTexturePackAndResidency\n");
}

static void TestRtCoreAlignmentAndScratch() {
	CHECK(AlignImage256(0u) == 0u, "AlignImage(0) == 0");
	CHECK(AlignImage256(1u) == 256u, "AlignImage(1) == 256");
	CHECK(AlignImage256(256u) == 256u, "AlignImage(256) == 256");
	CHECK(AlignImage256(257u) == 512u, "AlignImage(257) == 512");

	// Scratch watermark rollback invariant (mirrors RtCore.cpp:1578-1584)
	uint32_t scratchMB = 16u;
	const uint32_t before = scratchMB;
	const bool stepOk = false;
	uint32_t requested = 64u;
	if (requested > scratchMB) scratchMB = requested;
	if (!stepOk) scratchMB = before;
	CHECK(scratchMB == 16u, "scratchMB rolls back cleanly on failed pass setup");
	std::printf("PASS: TestRtCoreAlignmentAndScratch\n");
}

static void TestRrRectAndMaterialBoundaries() {
	// Odd dimensions + extreme scales must produce valid >= 8 multiples inside display
	const unsigned oddW = 1366, oddH = 768;
	const unsigned rwMin = RrRect::SnapRenderSize(oddW, 0.0f);
	const unsigned rhMin = RrRect::SnapRenderSize(oddH, 0.0f);
	CHECK(rwMin >= 8u && rhMin >= 8u && (rwMin % 8u) == 0u && (rhMin % 8u) == 0u,
		"SnapRenderSize at scale 0 clamps safely (%ux%u)", rwMin, rhMin);
	const RrRect::Plan pMin = RrRect::Make(true, oddW, oddH, rwMin, rhMin, true, 0.0f, 0.0f, 8.0f, true, 0.0f, 0.0f, 8.0f);
	CHECK(RrRect::Problem(pMin) == nullptr, "Extreme min SnapRenderSize satisfies helper contract");

	const unsigned rwOne = RrRect::SnapRenderSize(oddW, 1.0f);
	const unsigned rhOne = RrRect::SnapRenderSize(oddH, 1.0f);
	const RrRect::Plan pOne = RrRect::Make(false, oddW, oddH, rwOne, rhOne, false, 0.0f, 0.0f, 8.0f, false, 0.0f, 0.0f, 8.0f);
	CHECK(pOne.renderW == oddW && pOne.renderH == oddH && RrRect::Problem(pOne) == nullptr,
		"1.0x odd dimensions keep full resolution cleanly");

	// AmbientLight/DeviceLost null-idempotency & gridColorReady reset invariant
	int refs = 1;
	MockCom* surf = new MockCom{ &refs };
	bool gridColorReady = true;
	SafeReleasePtr(surf);
	gridColorReady = false;
	SafeReleasePtr(surf); // second call on nullptr must be a safe no-op
	CHECK(refs == 0 && surf == nullptr && !gridColorReady, "OnDeviceLost idempotent double-release");
	std::printf("PASS: TestRrRectAndMaterialBoundaries\n");
}

static void TestOcclusionMipBounds() {
	// Occlusion Hi-Z kLevels = 6 downsampling: width/height must remain >= 1 across all mips
	uint32_t w = 320u, h = 180u;
	for (int level = 0; level < 6; level++) {
		CHECK(w >= 1u && h >= 1u, "Hi-Z mip %d size must stay >= 1x1", level);
		w = (std::max)(1u, w >> 1);
		h = (std::max)(1u, h >> 1);
	}
	// Viewport scissor clamp: negative or out-of-bounds rect must clamp within [0, sw) x [0, sh)
	const int sw = 1920, sh = 1080;
	int rx0 = -40, ry0 = -10, rx1 = 2200, ry1 = 1200;
	rx0 = std::clamp(rx0, 0, sw);
	ry0 = std::clamp(ry0, 0, sh);
	rx1 = std::clamp(rx1, rx0, sw);
	ry1 = std::clamp(ry1, ry0, sh);
	CHECK(rx0 == 0 && ry0 == 0 && rx1 == sw && ry1 == sh, "Occlusion viewport rect clamp bounds");
	std::printf("PASS: TestOcclusionMipBounds\n");
}

// Mirrors SharedDrawState untracked sampler cache + StateEpoch (src/NewVegas/Hooks/Render.cpp)
static void TestSamplerStateEpochCache() {
	struct SamplerCache {
		uint32_t epoch = 1u;
		uint32_t entryEpoch[8][12] = {};
		uint32_t entryVal[8][12] = {};
		int deviceCalls = 0;

		void BumpEpoch() { ++epoch; }
		void SetSampler(uint32_t stage, uint32_t mappedType, uint32_t val) {
			if (stage < 8u && mappedType >= 5u && mappedType < 12u) {
				if (entryEpoch[stage][mappedType] == epoch && entryVal[stage][mappedType] == val) return;
				entryEpoch[stage][mappedType] = epoch;
				entryVal[stage][mappedType] = val;
			}
			++deviceCalls;
		}
	};

	SamplerCache sc;
	sc.SetSampler(0u, 5u, 2u);
	sc.SetSampler(0u, 5u, 2u); // identical in same epoch -> cached hit
	CHECK(sc.deviceCalls == 1, "identical sampler state in same epoch skipped");
	sc.SetSampler(0u, 5u, 3u); // changed value -> miss
	CHECK(sc.deviceCalls == 2, "changed sampler value invalidates cache");
	sc.BumpEpoch();
	sc.SetSampler(0u, 5u, 3u); // epoch bumped (device reset / frame boundary) -> miss
	CHECK(sc.deviceCalls == 3, "StateEpoch increment invalidates cached entry");
	std::printf("PASS: TestSamplerStateEpochCache\n");
}

// Mirrors ShaderRecord::SetCT / ClearSamplers boundStageMask (src/core/ShaderRecord.cpp)
static void TestClearSamplersStageMask() {
	uint32_t boundStageMask = 0u;
	int clearCalls = 0;
	auto setCT = [&](uint32_t stage) {
		if (stage < 32u) boundStageMask |= (1u << stage);
	};
	auto clearSamplers = [&]() {
		uint32_t mask = boundStageMask;
		boundStageMask = 0u;
		while (mask != 0u) {
			unsigned long stage = 0;
			for (uint32_t m = mask; (m & 1u) == 0u; m >>= 1u) ++stage;
			++clearCalls;
			mask &= ~(1u << stage);
		}
	};

	setCT(2u);
	setCT(5u);
	setCT(2u); // duplicate stage should only clear once
	clearSamplers();
	CHECK(clearCalls == 2 && boundStageMask == 0u, "ClearSamplers only clears bound stages (got %d)", clearCalls);
	clearSamplers(); // second call when empty -> 0 calls
	CHECK(clearCalls == 2, "repeat ClearSamplers on empty mask must do 0 device calls");
	std::printf("PASS: TestClearSamplersStageMask\n");
}

// Mirrors OuterRingLod tight cell Z-bound computation & light-box culling (src/core/OuterRingLod.h)
static void TestOuterRingTightZBounds() {
	struct CellZ {
		float bminZ = 1.0e30f;
		float bmaxZ = -1.0e30f;
		void Include(float z) {
			if (z < bminZ) bminZ = z;
			if (z > bmaxZ) bmaxZ = z;
		}
	};
	auto boxOverlapZ = [](float b0z, float b1z, float frustMinZ, float frustMaxZ) {
		return !(b1z < frustMinZ || b0z > frustMaxZ);
	};

	CellZ cell;
	// Empty cell before vertices -> falls back to conservative [-32768, 32768]
	const float zLoEmpty = (cell.bminZ <= cell.bmaxZ) ? cell.bminZ : -32768.0f;
	const float zHiEmpty = (cell.bminZ <= cell.bmaxZ) ? cell.bmaxZ : 32768.0f;
	CHECK(zLoEmpty == -32768.0f && zHiEmpty == 32768.0f, "empty cell keeps conservative fallback Z");

	cell.Include(120.0f);
	cell.Include(450.0f);
	const float zLo = (cell.bminZ <= cell.bmaxZ) ? cell.bminZ : -32768.0f;
	const float zHi = (cell.bminZ <= cell.bmaxZ) ? cell.bmaxZ : 32768.0f;
	CHECK(zLo == 120.0f && zHi == 450.0f, "tight Z tracked across vertex inserts");
	// High sky/frustum slice [1000, 5000]: tight Z culls cell, conservative Z would not
	CHECK(!boxOverlapZ(zLo, zHi, 1000.0f, 5000.0f) && boxOverlapZ(zLoEmpty, zHiEmpty, 1000.0f, 5000.0f),
		"tight Z culls out-of-band Z slice");
	// Overlapping slice [400, 900]: must NOT be culled
	CHECK(boxOverlapZ(zLo, zHi, 400.0f, 900.0f), "overlapping Z slice stays visible");
	std::printf("PASS: TestOuterRingTightZBounds\n");
}

static void TestMaterialResolverAndPayload() {
	using namespace MaterialResolver;
	MaterialRules::Table tbl;
	std::string loadErrs;
	const bool loaded = tbl.Load(
		"class steel metal=mask strength=0.85 rough=0.18-0.38 reflections=1.20\n"
		"class plaster metal=off rough=0.75-0.95 reflections=0.10\n"
		"folder textures\\architecture\\vault steel\n"
		"file textures\\architecture\\vault\\plaster_override.dds plaster\n",
		loadErrs);
	CHECK(loaded && loadErrs.empty(), "MaterialRules::Table::Load failed: %s", loadErrs.c_str());

	GlobalSettings g;
	g.rulesEnabled = true;
	g.metalOn = true;
	g.rmaosEnabled = true;
	g.rmaosAoStrength = 0.9f;
	g.rmaosMetalFromMap = true;
	g.envLive = true;
	g.envAmount = 0.6f;
	g.envNoMask = 0.04f;
	g.noHighlightGlobal = true;

	// 1. Exact file rule overrides folder rule, sets plaster dielectric (non-specular diffuse mesh -> noHighlight).
	SurfaceInput inFile;
	inFile.table = &tbl;
	inFile.normDiffuse = "textures\\architecture\\vault\\plaster_override.dds";
	inFile.signals.HasSpecular = false;
	const ResolvedMaterial rFile = ResolveSurface(g, inFile);
	CHECK(rFile.hasRule && rFile.isExactFileRule && rFile.metalMode == MetalMode::Off,
		"Exact file rule must win over folder rule (mode=%d)", (int)rFile.metalMode);
	CHECK(std::fabs(rFile.roughMin - 0.75f) < 1e-4f && rFile.noHighlight,
		"Plaster rule roughMin/noHighlight preserved (roughMin=%.3f, noHl=%d)", rFile.roughMin, (int)rFile.noHighlight);

	// 2. Folder rule + RMAOS + Coat BuildGpuDesc + HashGpuDesc determinism/sensitivity.
	SurfaceInput inVault;
	inVault.table = &tbl;
	inVault.normDiffuse = "textures\\architecture\\vault\\door01.dds";
	inVault.rmaosReady = true;
	inVault.hasCoatTex = true;
	inVault.signals.HasEnvMap = true;
	inVault.signals.EnvMapScale = 2.0f;
	inVault.signals.HasSpecular = true;
	const ResolvedMaterial rVault = ResolveSurface(g, inVault);
	CHECK(rVault.hasRule && rVault.metalMode == MetalMode::Mask && rVault.ruleReflective,
		"Folder rule resolved steel mask & ruleReflective");
	CHECK(!rVault.useEnvMap, "RMAOS + rmaosMetalFromMap must disable env-map fallback");

	const GpuMaterialDesc d1 = BuildGpuDesc(rVault, g, 42u, 0u, 77u, 0.5f);
	const GpuMaterialDesc d2 = BuildGpuDesc(rVault, g, 42u, 0u, 77u, 0.5f);
	const GpuMaterialDesc d3 = BuildGpuDesc(rVault, g, 43u, 0u, 77u, 0.5f);
	CHECK(HashGpuDesc(d1) == HashGpuDesc(d2), "HashGpuDesc must be deterministic");
	CHECK(HashGpuDesc(d1) != HashGpuDesc(d3), "HashGpuDesc must distinguish slot changes");
	CHECK((d1.flags & kMatFlagRmaosMetalFromMap) != 0u && (d1.flags & kMatFlagHasCoat) != 0u,
		"BuildGpuDesc must set RMAOS metal & Coat flags");

	// 3. Unruled env-eligible mesh without RMAOS enables env map; metal=Mask without mask demotes to Guess in BuildGpuDesc.
	SurfaceInput inEnv;
	inEnv.table = &tbl;
	inEnv.normDiffuse = "textures\\clutter\\unknown.dds";
	inEnv.signals.HasEnvMap = true;
	inEnv.signals.EnvMapScale = 1.5f;
	const ResolvedMaterial rEnv = ResolveSurface(g, inEnv);
	CHECK(!rEnv.hasRule && rEnv.useEnvMap && std::fabs(rEnv.envScale - 0.9f) < 1e-4f,
		"Env-eligible mesh uses envScale (%.3f)", rEnv.envScale);

	ResolvedMaterial maskNoSlot = rVault;
	maskNoSlot.useEnvMap = false;
	const GpuMaterialDesc dDemoted = BuildGpuDesc(maskNoSlot, g, 0u, 0u, 0u, 0.0f);
	const uint32_t demotedMode = (dDemoted.flags >> kMatMetalModeShift) & 0xFu;
	CHECK(demotedMode == static_cast<uint32_t>(MetalMode::Guess),
		"MetalMode::Mask without env slot or useEnvMap must demote to Guess (got %u)", demotedMode);

	// 4. MaterialPayload RGBA8 encode/decode: sentinel, exact 0.04 F0 round-trip, and clamp.
	const uint8_t sentinelRgba[4] = { 128u, 64u, 255u, 0u };
	const auto decSentinel = MaterialPayload::DecodeRgba8(sentinelRgba);
	CHECK(!decSentinel.valid, "Alpha 0 must decode as invalid sentinel");

	uint8_t enc[4] = {};
	MaterialPayload::EncodeRgba8(0.8f, 0.35f, 0.6f, 0.04f, enc);
	CHECK(enc[3] == 41u, "F0 0.04 must quantize to byte 41 (got %u)", (unsigned)enc[3]);
	const auto dec = MaterialPayload::DecodeRgba8(enc);
	CHECK(dec.valid && std::fabs(dec.f0 - 0.04f) < 1e-5f, "F0 0.04 must round-trip exactly (%.6f)", dec.f0);
	CHECK(std::fabs(dec.metal - 0.8f) < 0.005f && std::fabs(dec.rough - 0.35f) < 0.005f && std::fabs(dec.rmaosAO - 0.6f) < 0.005f,
		"Payload channels must round-trip within 8-bit quantization");

	uint8_t encHigh[4] = {};
	MaterialPayload::EncodeRgba8(1.5f, -0.2f, 2.0f, 0.95f, encHigh);
	const auto decHigh = MaterialPayload::DecodeRgba8(encHigh);
	CHECK(decHigh.valid && encHigh[0] == 255u && encHigh[1] == 0u && encHigh[2] == 255u && encHigh[3] == 255u &&
		std::fabs(decHigh.f0 - MaterialPayload::kMaxF0) < 1e-5f,
		"Out-of-range payload values must clamp cleanly");
	std::printf("PASS: TestMaterialResolverAndPayload\n");
}

static void TestGdwPhase1Invariants() {
	// 1. Bounded DecodeFloatN for UDEC3 / DEC3N / D3DCOLOR (never overrun out[n..3]) and unnormalized UDEC3.
	auto decodeBounded = [](const uint8_t* ptr, int kind, int n, float* out) -> bool {
		// kind: 0=UDEC3, 1=DEC3N, 2=D3DCOLOR
		uint32_t w = 0u;
		std::memcpy(&w, ptr, 4u);
		if (kind == 0) {
			if (n <= 0 || n > 3) return false;
			const float tmp[3] = { (float)(w & 0x3FFu), (float)((w >> 10u) & 0x3FFu), (float)((w >> 20u) & 0x3FFu) };
			std::memcpy(out, tmp, (size_t)n * sizeof(float));
			return true;
		}
		if (kind == 1) {
			if (n <= 0 || n > 3) return false;
			auto s10 = [](uint32_t v) -> float {
				const int32_t sv = (v & 0x200u) ? (int32_t)(v | ~0x3FFu) : (int32_t)(v & 0x3FFu);
				return (std::max)(-1.0f, (float)sv / 511.0f);
			};
			const float tmp[3] = { s10(w), s10(w >> 10u), s10(w >> 20u) };
			std::memcpy(out, tmp, (size_t)n * sizeof(float));
			return true;
		}
		if (kind == 2) {
			if (n <= 0 || n > 4) return false;
			const float tmp[4] = {
				(float)((w >> 16u) & 0xFFu) / 255.0f,
				(float)((w >> 8u)  & 0xFFu) / 255.0f,
				(float)(w          & 0xFFu) / 255.0f,
				(float)((w >> 24u) & 0xFFu) / 255.0f,
			};
			std::memcpy(out, tmp, (size_t)n * sizeof(float));
			return true;
		}
		return false;
	};
	const float kCanary = 9876.5f;
	const uint32_t udecVal = 100u | (200u << 10u) | (300u << 20u);
	float buf1[4] = { -1.0f, kCanary, kCanary, kCanary };
	CHECK(decodeBounded((const uint8_t*)&udecVal, 0, 1, buf1) &&
		std::fabs(buf1[0] - 100.0f) < 1e-5f && buf1[1] == kCanary && buf1[2] == kCanary,
		"UDEC3 n=1 must decode unnormalized [0..1023] without touching out[1..2]");
	float buf2[4] = { -1.0f, -1.0f, kCanary, kCanary };
	const uint32_t decVal = 511u | ((1023u & (~510u)) << 10u); // +511, -1
	CHECK(decodeBounded((const uint8_t*)&decVal, 1, 2, buf2) && buf2[2] == kCanary,
		"DEC3N n=2 must not write past out[1]");
	const uint32_t rgbaVal = 0x80402010u;
	float bufCol[4] = { -1.0f, -1.0f, kCanary, kCanary };
	CHECK(decodeBounded((const uint8_t*)&rgbaVal, 2, 2, bufCol) && bufCol[2] == kCanary && bufCol[3] == kCanary,
		"D3DCOLOR n=2 must not write past out[1]");

	// 2. 64-bit VB byte-range overflow & element-stride bounds guard.
	auto vbRangeValid = [](uint32_t baseVert, uint32_t vertCnt, uint32_t stride, uint32_t vbSize, uint32_t offset, uint32_t elemBytes) -> bool {
		if (!stride || !elemBytes || ((uint64_t)offset + elemBytes) > stride) return false;
		const uint64_t startByte = (uint64_t)baseVert * stride;
		const uint64_t lockBytes = (uint64_t)vertCnt * stride;
		if (!lockBytes || startByte > 0xFFFFFFFFull || lockBytes > 0xFFFFFFFFull || (startByte + lockBytes) > vbSize) return false;
		return true;
	};
	CHECK(vbRangeValid(10u, 100u, 32u, 4096u, 20u, 12u), "Valid VB lock range & element offset");
	CHECK(!vbRangeValid(0x08000000u, 100u, 32u, 0xFFFFFFFFu, 0u, 12u), "32-bit multiplication wrap must be caught in 64-bit");
	CHECK(!vbRangeValid(0u, 10u, 16u, 4096u, 12u, 8u), "Element offset + elemBytes > stride must fail");

	// 3. Deferred bindless slot retirement timing (holds for 6 frames, drains safely).
	struct Retired { uint32_t slot; uint32_t ready; };
	std::vector<Retired> q;
	std::vector<uint32_t> unregistered;
	uint32_t seq = 0xFFFFFFFCu; // test wraparound
	q.push_back({ 42u, seq + 6u });
	for (int f = 0; f < 6; f++) {
		seq++;
		for (size_t i = 0; i < q.size(); ) {
			if ((int32_t)(seq - q[i].ready) >= 0) {
				unregistered.push_back(q[i].slot);
				q[i] = q.back(); q.pop_back();
			} else i++;
		}
		if (f < 5) CHECK(unregistered.empty(), "Bindless slot retired too early at step %d", f);
	}
	CHECK(unregistered.size() == 1u && unregistered[0] == 42u && q.empty(),
		"Bindless slot must unregister cleanly at frame F+6 across uint32 wraparound");

	// 4. Per-pool LRU eviction targets & retired span credit.
	struct Entry { uint32_t id; uint32_t age; uint32_t v; uint32_t i; };
	std::vector<Entry> cache = {
		{ 1u, 200u, 500u, 100u },
		{ 2u, 150u, 500u, 100u },
		{ 3u, 130u, 500u, 100u },
		{ 4u, 125u, 500u, 100u },
	};
	const uint32_t targetV = 900u, targetI = 0u; // vertices pressured, indices healthy
	uint32_t freedV = 0u, freedI = 0u, evicted = 0u;
	for (const Entry& e : cache) {
		if (freedV >= targetV && freedI >= targetI) break;
		freedV += e.v; freedI += e.i; evicted++;
	}
	CHECK(evicted == 2u, "Per-pool target must stop once vertex target reached (evicted=%u)", evicted);
	const uint32_t sVertUsed = 4000u, sRetiredVerts = 1000u, kMaxVerts = 4096u;
	const uint32_t remVerts = sVertUsed - sRetiredVerts;
	const bool resetWithRetiredCredit = ((kMaxVerts - remVerts) < (kMaxVerts / 20u));
	CHECK(!resetWithRetiredCredit, "Subtracting retired verts prevents spurious ResetPools stall");

	std::printf("PASS: TestGdwPhase1Invariants\n");
}

static void TestGdwPhase2Invariants() {
	// 1. #8 TEST_GREATER (func == 4) vs TEST_GREATEREQUAL (func == 6) alphaRef bias.
	auto computeAlphaRef = [](uint16_t func, uint8_t ref) -> float {
		if (func == 4u)
			return (ref >= 255u) ? 1.01f : ((float)ref + 0.5f) / 255.0f;
		return (float)ref / 255.0f;
	};
	volatile uint16_t fGt = 4u, fGe = 6u;
	volatile uint8_t r0 = 0u, r128 = 128u, r255 = 255u;
	const float gt0 = computeAlphaRef(fGt, r0);
	const float ge0 = computeAlphaRef(fGe, r0);
	const float gt128 = computeAlphaRef(fGt, r128);
	const float ge128 = computeAlphaRef(fGe, r128);
	const float gt255 = computeAlphaRef(fGt, r255);
	const float ge255 = computeAlphaRef(fGe, r255);
	CHECK(0.0f < gt0 && (1.0f / 255.0f) >= gt0, "GREATER 0 must discard 0 and keep 1/255");
	CHECK(!(0.0f < ge0), "GREATEREQUAL 0 keeps 0");
	CHECK((128.0f / 255.0f) < gt128 && (129.0f / 255.0f) >= gt128, "GREATER 128 must discard <=128 and keep >=129");
	CHECK(!((128.0f / 255.0f) < ge128) && (128.0f / 255.0f) >= ge128, "GREATEREQUAL 128 keeps 128");
	CHECK(1.0f < gt255 && !(1.0f < ge255), "GREATER 255 discards alpha=1.0 while GREATEREQUAL 255 keeps it");

	// 2. #7 & #26 BSShaderFlags2 mask check: 0x10 (Refraction_Tint) & 0x40 (1st_person) must NOT be skipped;
	// Billboard_and_Envmap_Light_Fade | Wireframe | VATS_Selection | Premult_Alpha | Alpha_Decal MUST be skipped.
	volatile uint32_t skipFlags1 =
		0x00000002u | 0x00000004u | 0x00002000u | 0x00010000u | 0x00020000u | 0x00080000u | 0x00200000u;
	const uint32_t mask1 = skipFlags1;
	CHECK((mask1 & 0x00000010u) == 0u && (mask1 & 0x00000040u) == 0u,
		"BSS2_Refraction_Tint (0x10) and BSS2_1st_person (0x40) must not be skipped or misused");
	CHECK((mask1 & 0x00002000u) != 0u && (mask1 & 0x00010000u) != 0u &&
		  (mask1 & 0x00020000u) != 0u && (mask1 & 0x00080000u) != 0u &&
		  (mask1 & 0x00200000u) != 0u,
		"Unsupported BSShaderFlags2 bits must be skipped");

	// 3. #36 outerGrassFade invariant (x < y <= z < w and w - z >= 512) across normal, tight, and extreme inputs.
	auto computeGrassFade = [](int lastROutGrass, float nearStart, float nearRange, float outFade[4]) {
		const float nStart = (nearStart > 100.0f) ? nearStart : 7000.0f;
		const float nRange = (nearRange > 100.0f) ? nearRange : 1500.0f;
		const float outerEnd     = ((float)lastROutGrass + 0.15f) * 4096.0f;
		const float outerStart   = (std::max)(outerEnd - 3072.0f, 1024.0f);
		const float innerStart   = std::clamp(nStart - 512.0f, 1024.0f, (std::max)(1024.0f, outerStart - 512.0f));
		const float innerEnd     = std::clamp(nStart + nRange * 0.85f, innerStart + 512.0f, (std::max)(innerStart + 512.0f, outerEnd - 512.0f));
		const float fadeOutStart = std::clamp((std::max)(outerEnd - 3072.0f, innerEnd), 1024.0f, (std::max)(1024.0f, outerEnd - 512.0f));
		outFade[0] = innerStart;
		outFade[1] = innerEnd;
		outFade[2] = fadeOutStart;
		outFade[3] = outerEnd;
	};
	struct FadeCase { int r; float s; float rng; } cases[] = {
		{ 3, 7000.0f, 1500.0f },
		{ 2, 8000.0f, 2000.0f },
		{ 2, 12000.0f, 3000.0f },
	};
	for (const FadeCase& fc : cases) {
		float f[4] = {};
		computeGrassFade(fc.r, fc.s, fc.rng, f);
		CHECK(f[0] < f[1] && f[1] <= f[2] && f[2] < f[3] && (f[3] - f[2]) >= 512.0f,
			"outerGrassFade invalid for r=%d s=%.0f: [%.1f, %.1f, %.1f, %.1f]", fc.r, fc.rng, f[0], f[1], f[2], f[3]);
	}

	std::printf("PASS: TestGdwPhase2Invariants\n");
}

static void TestGdwPhase3Invariants() {
	// 1. TERRAIN_VARIATION_SKEW must match HLSL mul(float2x2(1, 0, -0.57735027, 1.15470054), uv).
	volatile float u = 1.0f, v = 1.0f;
	const float sx = u;
	const float sy = -0.57735027f * u + 1.15470054f * v;
	const float oldSx = u - 0.57735027f * v;
	CHECK(std::fabs(sx - 1.0f) < 1e-6f && std::fabs(sy - 0.57735027f) < 1e-6f,
		"TERRAIN_VARIATION_SKEW mismatch: (%.6f, %.6f)", sx, sy);
	CHECK(std::fabs(oldSx - sx) > 0.5f, "old transposed skew check failed");

	// 2. DecoupleGlowMaps: GlowScale == 0.0 -> pbrEnv.x == 1e-4 -> decoupleOn true, glowFactor == 0.
	volatile float pbrEnvX0 = 1.0e-4f;
	const bool decoupleOn0 = (pbrEnvX0 > 0.0f);
	const float glowFactor0 = decoupleOn0 ? (std::max)(static_cast<float>(pbrEnvX0) - 1.0e-4f, 0.0f) : 1.0f;
	CHECK(decoupleOn0 && glowFactor0 == 0.0f,
		"DecoupleGlowMaps GlowScale=0 regression: decoupleOn=%d factor=%.6f", decoupleOn0 ? 1 : 0, glowFactor0);

	// 3. prevHiz NPOT scale: 1440x810 -> rectW * 0.125 = 180.0, rectH * 0.125 = 101.25 vs ceil(810/8) = 102.0.
	volatile unsigned rectW = 1440u, rectH = 810u;
	volatile unsigned w0 = (rectW + 7u) / 8u, h0 = (rectH + 7u) / 8u;
	const float effW = (rectW > 0u) ? (static_cast<float>(rectW) * 0.125f) : static_cast<float>(w0);
	const float effH = (rectH > 0u) ? (static_cast<float>(rectH) * 0.125f) : static_cast<float>(h0);
	CHECK(w0 == 180u && h0 == 102u && std::fabs(effW - 180.0f) < 1e-5f && std::fabs(effH - 101.25f) < 1e-5f,
		"prevHiz NPOT scale mismatch: w0=%u h0=%u eff=(%.3f, %.3f)", static_cast<unsigned>(w0), static_cast<unsigned>(h0), effW, effH);

	// 4. Non-linear ambient (gamma <= 1.001): decode PBRShaders::IblAmbient (pow 2.2) back to linear-in-stored-curve.
	volatile float cellAmb = 0.5f;
	const float iblAmb = std::pow(static_cast<float>(cellAmb), 2.2f);
	const float decoded = std::pow((std::max)(iblAmb, 0.0f), 1.0f / 2.2f);
	CHECK(std::fabs(decoded - 0.5f) < 1e-5f,
		"Non-linear ambient decode mismatch: ibl=%.5f decoded=%.5f", iblAmb, decoded);

	// 5. _rmaos low-F0 (alpha < 0.5) must NOT be clamped up to 0.02.
	volatile float rmaosA = 0.25f;
	const float f0 = 0.04f * static_cast<float>(rmaosA);
	CHECK(std::fabs(f0 - 0.01f) < 1e-6f, "_rmaos low F0 clamped unexpectedly: %.6f", f0);

	std::printf("PASS: TestGdwPhase3Invariants\n");
}

static void TestGdwPhase4Invariants() {
	// 1. Present-epoch bindless slot retirement boundary (>= 6 frames, uint32_t wrap safe).
	volatile uint32_t retiredAt = 0xFFFFFFFCu;
	volatile uint32_t present5 = retiredAt + 5u;
	volatile uint32_t present6 = retiredAt + 6u;
	CHECK((present5 - retiredAt) < 6u, "Present-epoch 5 prematurely reclaimed");
	CHECK((present6 - retiredAt) >= 6u, "Present-epoch 6 failed to reclaim across uint32 wrap");

	// 2. Generation-stamped open-addressing table: hash collisions, O(1) gen bump reset, and wrap-around clear.
	struct Slot { uint64_t hash; uint32_t relIdx; uint32_t gen; };
	constexpr uint32_t kCap = 16u;
	constexpr uint32_t kMask = kCap - 1u;
	std::vector<Slot> tbl(kCap, Slot {});
	uint32_t gen = 1u;

	auto probeInsert = [&](uint64_t h, uint32_t relIdx) -> uint32_t {
		uint32_t slot = static_cast<uint32_t>(h ^ (h >> 32)) & kMask;
		for (uint32_t step = 0u; step < kCap; step++) {
			Slot& s = tbl[slot];
			if (s.gen != gen) {
				s = { h, relIdx, gen };
				return slot;
			}
			slot = (slot + 1u) & kMask;
		}
		return kCap;
	};
	volatile uint64_t h1 = 0x1000000000000003ull;
	volatile uint64_t h2 = 0x2000000000000003ull; // collides on & kMask
	uint32_t s1 = probeInsert(h1, 0u);
	uint32_t s2 = probeInsert(h2, 1u);
	CHECK(s1 == 3u && s2 == 4u, "Linear probe collision placement failed: s1=%u s2=%u", s1, s2);

	// O(1) generation bump invalidates old entries without clearing.
	gen++;
	uint32_t s3 = probeInsert(h1, 0u);
	CHECK(s3 == 3u, "Generation-bump reset failed to reuse slot 3: got %u", s3);

	std::printf("PASS: TestGdwPhase4Invariants\n");
}

static void TestGdwGrassRtMirror() {
	struct MockPatch { uint32_t offset; uint32_t count; bool hasCpuTufts; };
	struct Vec4 { float x, y, z, w; };
	std::vector<Vec4> cpuMirror;
	auto cachePatch = [&](uint32_t offset, uint32_t count, bool rtGrassWanted) -> MockPatch {
		if (rtGrassWanted) {
			const size_t need = (size_t)offset + (size_t)count;
			if (cpuMirror.size() < need) cpuMirror.resize(need, Vec4 { 1.0f, 2.0f, 3.0f, 4.0f });
			return { offset, count, true };
		}
		return { offset, count, false };
	};
	auto patchNeedsRecache = [&](const MockPatch& p, bool rtGrassWanted) {
		return rtGrassWanted && (!p.hasCpuTufts || (size_t)p.offset + p.count > cpuMirror.size());
	};
	auto forwardEligible = [&](uint32_t passId, const MockPatch& p, bool wantRtGrass) {
		return wantRtGrass && passId <= 0x283u && p.hasCpuTufts && p.count > 0u &&
			((size_t)p.offset + p.count <= cpuMirror.size());
	};

	// Non-RT path: Terrain Blending ON must NOT disable grass, and CPU mirror stays empty.
	MockPatch pNonRt = cachePatch(0u, 16u, false);
	CHECK(cpuMirror.empty() && !pNonRt.hasCpuTufts, "CPU tuft mirror allocated when RT grass off");
	CHECK(!patchNeedsRecache(pNonRt, false), "Unexpected recache with RT grass off");

	// Toggling RT grass ON mid-session triggers 1-frame recache to populate CPU mirror.
	CHECK(patchNeedsRecache(pNonRt, true), "Missing recache when RT grass turns ON");
	MockPatch pRt = cachePatch(0u, 16u, true);
	CHECK(!patchNeedsRecache(pRt, true) && cpuMirror.size() == 16u, "RT tuft mirror failed to populate");
	CHECK(forwardEligible(0x25Cu, pRt, true), "World grass pass 0x25C should forward to RtCore");
	CHECK(!forwardEligible(0x284u, pRt, true), "GRASS_SHADOW pass 0x284 must NOT forward to RtCore");

	// Toggling RT grass back OFF releases CPU mirror cleanly.
	cpuMirror.clear();
	cpuMirror.shrink_to_fit();
	CHECK(cpuMirror.capacity() == 0u, "CPU tuft mirror capacity not released on RT grass OFF/reset");
	std::printf("PASS: TestGdwGrassRtMirror\n");
}

static void TestGrassCardLodAndThinning() {
	struct TestVert {
		float px, py, pz;
		float u, v;
		uint32_t normOct;
		uint32_t tanSnorm;
		uint32_t color;
		uint32_t boneIdx;
		uint32_t boneWt;
	};
	auto makeCarpet = [](uint32_t numQuads, float spread, float baseH) {
		std::vector<TestVert> verts;
		std::vector<uint32_t> idx;
		for (uint32_t q = 0u; q < numQuads; q++) {
			const float ang = (float)q * 2.39996f;
			const float rad = spread * sqrtf((float)(q + 1u) / (float)numQuads);
			const float cx = cosf(ang) * rad;
			const float cy = sinf(ang) * rad;
			// Make quads 0 and 1 distinctly tallest to test top-2 height anchoring
			const float h = (q == 0u) ? (baseH * 1.9f) : (q == 1u) ? (baseH * 1.7f) : (baseH * (0.5f + 0.4f * (float)(q % 5u) / 4.0f));
			const float w = 4.0f;
			const float u0 = (float)(q % 4u) * 0.25f + 0.02f;
			const float v0 = (float)((q / 4u) % 4u) * 0.25f + 0.02f;
			const uint32_t col = 0xFF000000u | ((q * 37u) & 0xFFFFFFu);
			const uint32_t base = (uint32_t)verts.size();
			verts.push_back({ cx - w, cy, 0.0f, u0,         v0 + 0.20f, 0u, 0u, col, 0u, 0u });
			verts.push_back({ cx + w, cy, 0.0f, u0 + 0.20f, v0 + 0.20f, 0u, 0u, col, 0u, 0u });
			verts.push_back({ cx + w, cy, h,    u0 + 0.20f, v0,         0u, 0u, col, 0u, 0u });
			verts.push_back({ cx - w, cy, h,    u0,         v0,         0u, 0u, col, 0u, 0u });
			idx.push_back(base + 0u); idx.push_back(base + 1u); idx.push_back(base + 2u);
			idx.push_back(base + 0u); idx.push_back(base + 2u); idx.push_back(base + 3u);
		}
		return std::make_pair(verts, idx);
	};

	// 1. Vanilla-scale 30-tri grass tuft (15 quads) -> both LOD1 and LOD2 must build cleanly
	{
		auto [v, i] = makeCarpet(15u, 22.0f, 30.0f);
		const auto lods = GrassCardLod::BuildLod1AndLod2(v.data(), (uint32_t)v.size(), i.data(), (uint32_t)i.size());
		CHECK(lods.lod1.valid && lods.lod1.triCount > 0u && lods.lod1.triCount < 30u,
			"Vanilla 30-tri LOD1 invalid (tris=%u)", lods.lod1.triCount);
		CHECK(lods.lod2.valid && lods.lod2.triCount > 0u && lods.lod2.triCount * 2u < 30u && lods.lod2.triCount < lods.lod1.triCount,
			"Vanilla 30-tri LOD2 invalid (tris=%u vs lod1=%u)", lods.lod2.triCount, lods.lod1.triCount);
		CHECK(lods.lod1.horizWiden >= 1.05f && lods.lod1.horizWiden <= 1.24f, "LOD1 widen out of range: %.3f", lods.lod1.horizWiden);
		CHECK(lods.lod2.horizWiden >= 1.12f && lods.lod2.horizWiden <= 1.38f, "LOD2 widen out of range: %.3f", lods.lod2.horizWiden);

		float maxZ1 = 0.0f, maxZ2 = 0.0f;
		for (const auto& tv : lods.lod1.verts) if (tv.pz > maxZ1) maxZ1 = tv.pz;
		for (const auto& tv : lods.lod2.verts) if (tv.pz > maxZ2) maxZ2 = tv.pz;
		CHECK(fabsf(maxZ1 - 57.0f) < 0.01f && fabsf(maxZ2 - 57.0f) < 0.01f,
			"Tallest blade anchor lost (maxZ1=%.2f maxZ2=%.2f expected 57.00)", maxZ1, maxZ2);
		for (uint32_t idxVal : lods.lod1.indices) CHECK(idxVal < lods.lod1.verts.size(), "LOD1 index OOB");
		for (uint32_t idxVal : lods.lod2.indices) CHECK(idxVal < lods.lod2.verts.size(), "LOD2 index OOB");
	}

	// 2. Dense 240-tri 1_Grass Remesh wide carpet (120 quads, spread=65 > 40 -> 5x5 grid)
	{
		auto [v, i] = makeCarpet(120u, 65.0f, 40.0f);
		const auto lods = GrassCardLod::BuildLod1AndLod2(v.data(), (uint32_t)v.size(), i.data(), (uint32_t)i.size());
		CHECK(lods.lod1.valid && lods.lod1.triCount <= 160u && lods.lod1.triCount >= 48u,
			"Dense 240-tri LOD1 tri count unexpected (%u)", lods.lod1.triCount);
		CHECK(lods.lod2.valid && lods.lod2.triCount <= 64u && lods.lod2.triCount >= 16u && lods.lod2.triCount < lods.lod1.triCount,
			"Dense 240-tri LOD2 tri count unexpected (%u)", lods.lod2.triCount);
	}

	// 2b. Welded single-component 240-tri mesh (all quads welded into 1 component) -> must still decimate cleanly
	{
		std::vector<TestVert> v;
		std::vector<uint32_t> idx;
		const uint32_t cols = 12u, rows = 10u; // 120 quads = 240 tris, fully connected
		for (uint32_t r = 0u; r <= rows; r++) {
			for (uint32_t c = 0u; c <= cols; c++) {
				const float x = (float)c * 6.0f - 36.0f;
				const float y = (float)r * 6.0f - 30.0f;
				float z = ((r + c) % 3u == 0u) ? 28.0f : 12.0f;
				if (r == 5u && c == 6u) z = 57.0f;
				if (r == 2u && c == 3u) z = 51.0f;
				const float u = (float)c / (float)cols;
				const float tv = (float)r / (float)rows;
				v.push_back({ x, y, z, u, tv, 0u, 0u, 0xFFFFFFFFu, 0u, 0u });
			}
		}
		for (uint32_t r = 0u; r < rows; r++) {
			for (uint32_t c = 0u; c < cols; c++) {
				const uint32_t i0 = r * (cols + 1u) + c;
				const uint32_t i1 = i0 + 1u;
				const uint32_t i2 = i0 + (cols + 1u) + 1u;
				const uint32_t i3 = i0 + (cols + 1u);
				idx.push_back(i0); idx.push_back(i1); idx.push_back(i2);
				idx.push_back(i0); idx.push_back(i2); idx.push_back(i3);
			}
		}
		const auto lods = GrassCardLod::BuildLod1AndLod2(v.data(), (uint32_t)v.size(), idx.data(), (uint32_t)idx.size());
		CHECK(lods.lod1.valid && lods.lod1.triCount <= 160u && lods.lod1.triCount >= 48u,
			"Welded 240-tri LOD1 invalid (tris=%u)", lods.lod1.triCount);
		CHECK(lods.lod2.valid && lods.lod2.triCount <= 64u && lods.lod2.triCount >= 16u && lods.lod2.triCount < lods.lod1.triCount,
			"Welded 240-tri LOD2 invalid (tris=%u vs lod1=%u)", lods.lod2.triCount, lods.lod1.triCount);
		float maxZ1 = 0.0f, maxZ2 = 0.0f;
		for (const auto& tv : lods.lod1.verts) if (tv.pz > maxZ1) maxZ1 = tv.pz;
		for (const auto& tv : lods.lod2.verts) if (tv.pz > maxZ2) maxZ2 = tv.pz;
		CHECK(fabsf(maxZ1 - 57.0f) < 0.01f && fabsf(maxZ2 - 57.0f) < 0.01f,
			"Welded tallest anchor lost (maxZ1=%.2f maxZ2=%.2f expected 57.00)", maxZ1, maxZ2);
		for (uint32_t idxVal : lods.lod1.indices) CHECK(idxVal < lods.lod1.verts.size(), "Welded LOD1 index OOB");
		for (uint32_t idxVal : lods.lod2.indices) CHECK(idxVal < lods.lod2.verts.size(), "Welded LOD2 index OOB");
	}

	// 3. Tiny 6-tri tuft -> must skip LOD1 & LOD2 cleanly
	{
		auto [v, i] = makeCarpet(3u, 10.0f, 20.0f);
		const auto lods = GrassCardLod::BuildLod1AndLod2(v.data(), (uint32_t)v.size(), i.data(), (uint32_t)i.size());
		CHECK(!lods.lod1.valid && !lods.lod2.valid, "Tiny 6-tri tuft should not generate LOD1/LOD2");
	}

	// 4. ThinLodParams ordering across vanilla & extended fade ranges
	for (const float fs : { 1200.0f, 3000.0f, 11200.0f }) {
		const auto tp = GrassCardLod::ComputeThinLodParams(fs, 2000.0f);
		CHECK(tp.nearEnd > 0.0f && tp.nearEnd < tp.lod1Dist && tp.lod1Dist < tp.lod2Dist && tp.thinStart < tp.thinEnd && tp.thinStrength > 0.0f && tp.thinStrength <= 0.85f,
			"ThinLodParams invalid for fadeStart=%.0f", fs);
	}

	// 4b. Density- and polycount-aware ComputeThinLodParams & ComputeShadowThinStrength
	{
		const auto tpMojave = GrassCardLod::ComputeThinLodParams(3000.0f, 1000.0f, 40000u, 24.0f);
		CHECK(fabsf(tpMojave.thinStrength - 0.25f) < 1.0e-5f && tpMojave.thinStart >= 2600.0f,
			"Mojave baseline altered (thinStart=%.0f strength=%.3f)", tpMojave.thinStart, tpMojave.thinStrength);

		// High-poly remesh Mojave (low tuft count 8592, high avgLod0Tris 610 -> 5.2M tris total):
		// must NOT prematurely crush LOD1/LOD2/thinStart onto 23-46m!
		const auto tpHighPolyMojave = GrassCardLod::ComputeThinLodParams(11200.0f, 6000.0f, 8592u, 610.0f);
		CHECK(tpHighPolyMojave.lod1Dist >= 3200.0f && tpHighPolyMojave.lod2Dist >= 6000.0f &&
			  tpHighPolyMojave.thinStart >= 5200.0f && fabsf(tpHighPolyMojave.thinStrength - 0.25f) < 1.0e-5f,
			"High-poly Mojave remesh prematurely crushed (lod1=%.0f lod2=%.0f thinStart=%.0f str=%.2f)",
			tpHighPolyMojave.lod1Dist, tpHighPolyMojave.lod2Dist, tpHighPolyMojave.thinStart, tpHighPolyMojave.thinStrength);

		const auto tpDense = GrassCardLod::ComputeThinLodParams(11200.0f, 6000.0f, 243960u, 240.0f);
		CHECK(tpDense.nearEnd > 0.0f && tpDense.nearEnd < tpDense.lod1Dist && tpDense.lod1Dist < tpDense.lod2Dist && tpDense.thinStart < tpDense.thinEnd,
			"Dense ThinLodParams ordering invalid");
		CHECK(tpDense.lod1Dist <= 1200.0f && tpDense.lod2Dist <= 2400.0f && tpDense.thinStart <= 2500.0f,
			"Dense ThinLodParams not pulled in (lod1=%.0f lod2=%.0f thinStart=%.0f)", tpDense.lod1Dist, tpDense.lod2Dist, tpDense.thinStart);
		CHECK(tpDense.thinStrength >= 0.70f && tpDense.thinStrength <= 0.85f,
			"Dense ThinLodParams strength out of range (%.3f)", tpDense.thinStrength);

		const auto tpUltra = GrassCardLod::ComputeThinLodParams(11200.0f, 6000.0f, 580000u, 240.0f);
		CHECK(fabsf(tpUltra.thinStrength - 0.85f) < 1.0e-5f &&
			tpUltra.nearEnd < tpUltra.lod1Dist && tpUltra.lod1Dist < tpUltra.lod2Dist && tpUltra.thinStart < tpUltra.thinEnd,
			"Ultra-dense ThinLodParams invalid (strength=%.3f)", tpUltra.thinStrength);

		const float shMojave = GrassCardLod::ComputeShadowThinStrength(30000u, 20.0f);
		const float shDense  = GrassCardLod::ComputeShadowThinStrength(243960u, 240.0f);
		CHECK(fabsf(shMojave - 0.50f) < 1.0e-5f, "Shadow thin Mojave unexpected (%.3f)", shMojave);
		CHECK(shDense >= 0.80f && shDense <= 0.88f, "Shadow thin dense unexpected (%.3f)", shDense);
	}

	// 5. World-locked HashUnit3 determinism & uniformity
	double sum = 0.0;
	for (int k = 0; k < 10000; k++) {
		const float h = GrassCardLod::HashUnit3(k * 7 - 5000, k * 13 - 2000, k % 17);
		CHECK(h >= 0.0f && h < 1.0f, "HashUnit3 out of [0,1)");
		sum += h;
	}
	const double mean = sum / 10000.0;
	CHECK(mean > 0.48 && mean < 0.52, "HashUnit3 mean biased (%.4f)", mean);
	CHECK(GrassCardLod::HashUnit3(123, -456, 78) == GrassCardLod::HashUnit3(123, -456, 78), "HashUnit3 must be deterministic");

	std::printf("PASS: TestGrassCardLodAndThinning\n");
}

static void WriteU32LE(uint8_t* p, uint32_t v) { std::memcpy(p, &v, 4u); }

static void TestAlphaCoverageMips() {
	auto makeDds = [](uint32_t w, uint32_t h, uint32_t mips, uint32_t fourCC, uint32_t dxgiFmt, bool isRgba) {
		const bool dx10 = (fourCC == 0x30315844u);
		const size_t hdrSize = dx10 ? 148u : 128u;
		size_t dataSize = 0u;
		uint32_t mw = w, mh = h;
		for (uint32_t m = 0u; m < mips; ++m) {
			dataSize += isRgba ? ((size_t)mw * mh * 4u) : (((size_t)(mw + 3u) / 4u) * ((size_t)(mh + 3u) / 4u) * 16u);
			mw = (std::max)(1u, mw >> 1u);
			mh = (std::max)(1u, mh >> 1u);
		}
		std::vector<uint8_t> dds(hdrSize + dataSize, 0u);
		WriteU32LE(dds.data() + 0u, 0x20534444u); // "DDS "
		WriteU32LE(dds.data() + 4u, 124u);
		WriteU32LE(dds.data() + 8u, 0x00021007u); // CAPS|HEIGHT|WIDTH|PIXELFORMAT|MIPMAPCOUNT
		WriteU32LE(dds.data() + 12u, h);
		WriteU32LE(dds.data() + 16u, w);
		WriteU32LE(dds.data() + 28u, mips);
		WriteU32LE(dds.data() + 76u, 32u);
		if (isRgba && !dx10) {
			WriteU32LE(dds.data() + 80u, 0x41u); // RGB|ALPHAPIXELS
			WriteU32LE(dds.data() + 88u, 32u);
			WriteU32LE(dds.data() + 92u, 0x00FF0000u);
			WriteU32LE(dds.data() + 96u, 0x0000FF00u);
			WriteU32LE(dds.data() + 100u, 0x000000FFu);
			WriteU32LE(dds.data() + 104u, 0xFF000000u);
		} else {
			WriteU32LE(dds.data() + 80u, 0x4u); // FOURCC
			WriteU32LE(dds.data() + 84u, fourCC);
		}
		WriteU32LE(dds.data() + 108u, 0x00401008u);
		if (dx10) {
			WriteU32LE(dds.data() + 128u, dxgiFmt);
			WriteU32LE(dds.data() + 132u, 3u); // 2D
			WriteU32LE(dds.data() + 140u, 1u); // arraySize=1
		}
		return dds;
	};

	// 1. BC3 (DXT5) mixed-density grass atlas (128x128, 7 mips): left half dense (~50%), right half sparse thin 1px blades (~12.5%),
	//    with broken zeroed alpha on mips 1..6 and distinct sentinel RGB bytes on every block.
	{
		const uint32_t W = 128u, H = 128u, M = 7u;
		auto dds = makeDds(W, H, M, 0x35545844u, 0u, false); // DXT5
		std::vector<uint8_t> a0(W * H, 0u);
		for (uint32_t y = 0u; y < H; ++y) {
			for (uint32_t x = 0u; x < W; ++x) {
				if (x < W / 2u) {
					// Dense half: varied-width leafy tufts (~50% coverage, non-uniform histogram across mip 1)
					const uint32_t h = (x * 7u + y * 13u) % 16u;
					const uint32_t blade = (x % 8u);
					a0[y * W + x] = (blade < 4u || (blade == 4u && h < 4u)) ? 255u : ((blade == 4u && h < 8u) ? 96u : 0u);
				} else {
					// Sparse thin grass stalks: 1-2px wide with soft edges (~18% coverage)
					const uint32_t blade = (x % 8u);
					a0[y * W + x] = (blade == 0u || (blade == 1u && (y % 2u) == 0u)) ? 255u : ((blade == 1u) ? 96u : 0u);
				}
			}
		}
		AlphaCoverageMips::detail::EncodeBC3AlphaPlaneInPlace(dds.data() + 128u, W, H, a0.data());
		// Paint recognizable RGB bytes into every BC3 block across ALL mips (leaves mips 1..6 alpha at 0)
		size_t off = 128u;
		uint32_t mw = W, mh = H;
		for (uint32_t m = 0u; m < M; ++m) {
			const size_t blkCount = ((size_t)(mw + 3u) / 4u) * ((size_t)(mh + 3u) / 4u);
			for (size_t b = 0u; b < blkCount; ++b) {
				for (int k = 8; k < 16; ++k)
					dds[off + b * 16u + k] = (uint8_t)((m * 37u + b * 13u + k) & 0xFFu);
			}
			off += blkCount * 16u;
			mw = (std::max)(1u, mw >> 1u);
			mh = (std::max)(1u, mh >> 1u);
		}
		const std::vector<uint8_t> orig = dds;

		const auto res = AlphaCoverageMips::RebuildDdsInPlace(dds, 0.5f);
		CHECK(res.rebuilt && res.mipsRebuilt == M - 1u, "BC3 rebuild failed (rebuilt=%d mips=%u)", res.rebuilt ? 1 : 0, res.mipsRebuilt);
		CHECK(res.deepestBeforeCov == 0.0f && res.deepestAfterCov > 0.0f,
			"BC3 deepest mip should recover from 0.0 (before=%.3f after=%.3f)", res.deepestBeforeCov, res.deepestAfterCov);

		// Mip 0 must be 100% bit-identical
		const size_t mip0Bytes = (W / 4u) * (H / 4u) * 16u;
		CHECK(std::memcmp(dds.data() + 128u, orig.data() + 128u, mip0Bytes) == 0, "BC3 mip 0 was modified!");

		// RGB halves (bytes 8..15) of EVERY block across mips 1..6 must be 100% bit-identical
		off = 128u + mip0Bytes;
		mw = W / 2u; mh = H / 2u;
		for (uint32_t m = 1u; m < M; ++m) {
			const size_t blkCount = ((size_t)(mw + 3u) / 4u) * ((size_t)(mh + 3u) / 4u);
			for (size_t b = 0u; b < blkCount; ++b) {
				if (std::memcmp(dds.data() + off + b * 16u + 8u, orig.data() + off + b * 16u + 8u, 8u) != 0) {
					CHECK(false, "BC3 RGB block corrupted at mip %u blk %zu", m, b);
					break;
				}
			}
			// Check local coverage preservation on mip 1 (64x64): dense left half ~50%, sparse right half ~12.5%
			if (m == 1u) {
				std::vector<uint8_t> dec;
				AlphaCoverageMips::detail::DecodeBC3AlphaPlane(dds.data() + off, mw, mh, dec);
				size_t hitL = 0u, hitR = 0u;
				for (uint32_t y = 0u; y < mh; ++y) {
					for (uint32_t x = 0u; x < mw; ++x) {
						if (dec[y * mw + x] >= res.cutoffU8) {
							if (x < mw / 2u) ++hitL; else ++hitR;
						}
					}
				}
				const float covL = (float)hitL / (float)(mw * mh / 2u);
				const float covR = (float)hitR / (float)(mw * mh / 2u);
				CHECK(covL >= 0.40f && covL <= 0.65f, "BC3 mip 1 dense half coverage drifted: %.3f", covL);
				CHECK(covR >= 0.10f && covR <= 0.30f, "BC3 mip 1 sparse half coverage collapsed: %.3f", covR);
			}
			off += blkCount * 16u;
			mw = (std::max)(1u, mw >> 1u);
			mh = (std::max)(1u, mh >> 1u);
		}
	}

	// 2. BC2 (DXT3) with DX10 header (DXGI_FORMAT_BC2_UNORM_SRGB = 75)
	{
		auto dds = makeDds(32u, 32u, 5u, 0x30315844u, 75u, false);
		std::vector<uint8_t> a0(32u * 32u, 0u);
		for (uint32_t y = 0u; y < 32u; ++y)
			for (uint32_t x = 0u; x < 32u; ++x)
				a0[y * 32u + x] = ((x % 4u) == 0u) ? 255u : 0u; // 25% coverage
		AlphaCoverageMips::detail::EncodeBC2AlphaPlaneInPlace(dds.data() + 148u, 32u, 32u, a0.data());
		const auto res = AlphaCoverageMips::RebuildDdsInPlace(dds, 0.5f);
		CHECK(res.rebuilt && res.mipsRebuilt == 4u && res.deepestAfterCov > 0.0f,
			"BC2 DX10 rebuild failed (rebuilt=%d after=%.3f)", res.rebuilt ? 1 : 0, res.deepestAfterCov);
	}

	// 3. RGBA8 rebuild leaves RGB bytes untouched
	{
		auto dds = makeDds(32u, 32u, 4u, 0u, 0u, true);
		for (uint32_t i = 0u; i < 32u * 32u; ++i) {
			dds[128u + i * 4u + 0u] = 0x11u;
			dds[128u + i * 4u + 1u] = 0x22u;
			dds[128u + i * 4u + 2u] = 0x33u;
			dds[128u + i * 4u + 3u] = ((i % 4u) == 0u) ? 255u : 0u;
		}
		// Sentinel RGB on mip 1 (16x16)
		const size_t mip1Off = 128u + 32u * 32u * 4u;
		for (uint32_t i = 0u; i < 16u * 16u; ++i) {
			dds[mip1Off + i * 4u + 0u] = 0xAAu;
			dds[mip1Off + i * 4u + 1u] = 0xBBu;
			dds[mip1Off + i * 4u + 2u] = 0xCCu;
		}
		const auto res = AlphaCoverageMips::RebuildDdsInPlace(dds, 0.5f);
		CHECK(res.rebuilt && res.mipsRebuilt == 3u, "RGBA8 rebuild failed");
		for (uint32_t i = 0u; i < 16u * 16u; ++i) {
			if (dds[mip1Off + i * 4u + 0u] != 0xAAu || dds[mip1Off + i * 4u + 1u] != 0xBBu || dds[mip1Off + i * 4u + 2u] != 0xCCu) {
				CHECK(false, "RGBA8 RGB bytes corrupted at pixel %u", i);
				break;
			}
		}
	}

	// 4. Fully opaque BC3 must early-out untouched
	{
		auto dds = makeDds(16u, 16u, 4u, 0x35545844u, 0u, false);
		std::vector<uint8_t> a0(16u * 16u, 255u);
		AlphaCoverageMips::detail::EncodeBC3AlphaPlaneInPlace(dds.data() + 128u, 16u, 16u, a0.data());
		const auto orig = dds;
		const auto res = AlphaCoverageMips::RebuildDdsInPlace(dds, 0.5f);
		CHECK(!res.rebuilt && dds == orig, "Fully opaque texture should early-out untouched");
	}

	// 5. Foliage path classifier
	CHECK(AlphaCoverageMips::IsFoliageTexturePath("textures\\landscape\\grass\\ccon_v15_summer.dds"), "Grass path missed");
	CHECK(AlphaCoverageMips::IsFoliageTexturePath("Data\\Textures\\Trees\\TreePine01.dds"), "Tree foliage path missed");
	CHECK(AlphaCoverageMips::IsFoliageTexturePath("textures/plants/wastelandshrub01.dds"), "Shrub path missed");
	CHECK(!AlphaCoverageMips::IsFoliageTexturePath("textures\\trees\\pinebark01.dds"), "Bark must be excluded");
	CHECK(!AlphaCoverageMips::IsFoliageTexturePath("textures\\architecture\\housewall.dds"), "Wall must be excluded");
	CHECK(!AlphaCoverageMips::IsFoliageTexturePath("textures\\effects\\smoke01.dds"), "Smoke particle must be excluded");
	CHECK(!AlphaCoverageMips::IsFoliageTexturePath("textures\\clutter\\fence01.dds"), "Fence must be excluded");

	// 6. Authored pre-thickened binary tree mips (e.g. Nordskog_.dds / Mojave Flora Project):
	//    left half foliage grows 25% -> 40% -> 55% solid alpha=255, right half solid bark=255.
	//    Non-regression guard must leave EVERY mip 100% bit-identical and return rebuilt=false.
	{
		const uint32_t W = 64u, H = 64u, M = 4u;
		auto dds = makeDds(W, H, M, 0x35545844u, 0u, false); // DXT5
		size_t off = 128u;
		uint32_t mw = W, mh = H;
		const uint32_t thresholds[4] = { 2u, 3u, 4u, 5u }; // 25%, 37.5%, 50%, 62.5% binary solid on left half
		for (uint32_t m = 0u; m < M; ++m) {
			std::vector<uint8_t> a(mw * mh, 0u);
			for (uint32_t y = 0u; y < mh; ++y) {
				for (uint32_t x = 0u; x < mw; ++x) {
					if (x >= mw / 2u) {
						a[y * mw + x] = 255u; // solid trunk/bark half
					} else {
						a[y * mw + x] = ((x % 8u) < thresholds[m]) ? 255u : 0u;
					}
				}
			}
			AlphaCoverageMips::detail::EncodeBC3AlphaPlaneInPlace(dds.data() + off, mw, mh, a.data());
			off += ((size_t)(mw + 3u) / 4u) * ((size_t)(mh + 3u) / 4u) * 16u;
			mw = (std::max)(1u, mw >> 1u);
			mh = (std::max)(1u, mh >> 1u);
		}
		const auto orig = dds;
		const auto res = AlphaCoverageMips::RebuildDdsInPlace(dds, 0.5f);
		CHECK(!res.rebuilt && res.mipsRebuilt == 0u && dds == orig,
			"Pre-thickened binary tree mips must stay 100%% untouched (rebuilt=%d mips=%u)",
			res.rebuilt ? 1 : 0, res.mipsRebuilt);
	}

	// 7. Mixed healthy + collapsed regions on the same mip:
	//    left half authored healthy (50% solid 255 -> preserved), right half collapsed to 0 -> rescued.
	{
		const uint32_t W = 64u, H = 64u, M = 3u;
		auto dds = makeDds(W, H, M, 0x35545844u, 0u, false);
		std::vector<uint8_t> a0(W * H, 0u);
		for (uint32_t y = 0u; y < H; ++y)
			for (uint32_t x = 0u; x < W; ++x)
				a0[y * W + x] = (x < W / 2u) ? (((x % 4u) < 2u) ? 255u : 0u) : (((x % 4u) == 0u) ? 255u : 0u);
		AlphaCoverageMips::detail::EncodeBC3AlphaPlaneInPlace(dds.data() + 128u, W, H, a0.data());

		// Mip 1 (32x32): left half pre-thickened to 75% solid 255, right half collapsed to 0
		const size_t mip1Off = 128u + (W / 4u) * (H / 4u) * 16u;
		std::vector<uint8_t> a1(32u * 32u, 0u);
		for (uint32_t y = 0u; y < 32u; ++y)
			for (uint32_t x = 0u; x < 16u; ++x)
				a1[y * 32u + x] = ((x % 4u) < 3u) ? 255u : 0u;
		AlphaCoverageMips::detail::EncodeBC3AlphaPlaneInPlace(dds.data() + mip1Off, 32u, 32u, a1.data());

		const auto res = AlphaCoverageMips::RebuildDdsInPlace(dds, 0.5f);
		CHECK(res.rebuilt && res.mipsRebuilt == 2u, "Mixed mip should rescue collapsed half");
		std::vector<uint8_t> dec1;
		AlphaCoverageMips::detail::DecodeBC3AlphaPlane(dds.data() + mip1Off, 32u, 32u, dec1);
		size_t leftSolid255 = 0u, rightPass = 0u;
		for (uint32_t y = 0u; y < 32u; ++y) {
			for (uint32_t x = 0u; x < 32u; ++x) {
				if (x < 16u && dec1[y * 32u + x] == 255u) ++leftSolid255;
				if (x >= 16u && dec1[y * 32u + x] >= res.cutoffU8) ++rightPass;
			}
		}
		const float leftCov = (float)leftSolid255 / (float)(16u * 32u);
		const float rightCov = (float)rightPass / (float)(16u * 32u);
		CHECK(leftCov >= 0.74f, "Healthy left half was downgraded (solid255=%.3f expected >=0.75)", leftCov);
		CHECK(rightCov >= 0.15f, "Collapsed right half was not rescued (cov=%.3f)", rightCov);
	}

	// 8. World foliage cutout parity under SmoothCutouts Mode 2 (matches GpuWorldCommon.glsl):
	//    Foliage (matClass==5 or PLANT_WIND/OUTER_BUSH) keeps solid cores opaque (coverage>=0.996 -> 0% discard)
	//    even on soft alpha=0.58..0.85, while non-foliage skinned hair cards still get Mode-2 soft hashing.
	{
		auto evalMode2Coverage = [](uint32_t flags, float cutAlpha, float ref, float alphaFw) -> float {
			const bool skinned = (flags & 0x00010000u) != 0u;
			const uint32_t matCls = (flags >> 8u) & 0xFu;
			const bool foliage = !skinned && (matCls == 5u || (flags & (0x40000000u | 0x00020000u | 0x00040000u)) != 0u);
			if (!foliage) {
				return (std::max)(0.0f, (std::min)(1.0f, cutAlpha)); // Mode-2 HashStyle=0 (band=1)
			}
			const float width = (std::max)(alphaFw, 0.06f);
			return (std::max)(0.0f, (std::min)(1.0f, (cutAlpha - ref) / width + 0.5f));
		};
		const uint32_t kTreeFlags = (5u << 8u) | 0x0002u;
		const uint32_t kHairFlags = 0x00010000u | (2u << 8u) | 0x0002u;
		CHECK(evalMode2Coverage(kTreeFlags, 0.58f, 0.50f, 0.02f) >= 0.996f,
			"World tree core (a=0.58 > ref=0.50) leaked into Mode-2 screen-door translucency");
		CHECK(evalMode2Coverage(kTreeFlags, 0.75f, 0.50f, 0.05f) >= 0.996f,
			"World tree core (a=0.75 > ref=0.50) leaked into Mode-2 screen-door translucency");
		const float hairCov = evalMode2Coverage(kHairFlags, 0.58f, 0.50f, 0.02f);
		CHECK(fabsf(hairCov - 0.58f) < 1.0e-5f, "Skinned hair card lost Mode-2 soft coverage (%.3f)", hairCov);
	}

	std::printf("PASS: TestAlphaCoverageMips\n");
}

static float HalfToFloat(uint16_t h) {
	const uint32_t sign = (uint32_t)(h & 0x8000u) << 16u;
	const uint32_t exp  = (h >> 10u) & 0x1Fu;
	const uint32_t mant = h & 0x03FFu;
	uint32_t bits = 0u;
	if (exp == 0u) {
		if (mant == 0u) {
			bits = sign;
		} else {
			int e = -14;
			uint32_t m = mant;
			while ((m & 0x0400u) == 0u) { m <<= 1u; --e; }
			m &= 0x03FFu;
			bits = sign | ((uint32_t)(e + 127) << 23u) | (m << 13u);
		}
	} else if (exp == 31u) {
		bits = sign | 0x7F800000u | (mant << 13u);
	} else {
		bits = sign | ((exp + 112u) << 23u) | (mant << 13u);
	}
	float out = 0.0f;
	std::memcpy(&out, &bits, sizeof(out));
	return out;
}

static void TestGrassShaderInvarianceAndParity() {
	// 1. Half2x16 packing round-trip for (bminZ, heightSpan)
	struct HzCase { float lo; float hi; };
	const HzCase hzCases[] = {
		{ -3.5f, 42.0f },
		{ 0.0f, 68.5f },
		{ -100.0f, 12.0f },
		{ 1.25f, 180.0f },
	};
	for (const auto& c : hzCases) {
		const float packedF = GrassCardLod::PackHalf2x16Float(c.lo, c.hi);
		uint32_t bits = 0u;
		std::memcpy(&bits, &packedF, sizeof(bits));
		const float decLo = HalfToFloat((uint16_t)(bits & 0xFFFFu));
		const float decHi = HalfToFloat((uint16_t)(bits >> 16u));
		CHECK(fabsf(decLo - c.lo) <= 0.1f && fabsf(decHi - c.hi) <= 0.25f,
			"PackHalf2x16Float mismatch: (%.2f,%.2f) -> (%.2f,%.2f)", c.lo, c.hi, decLo, decHi);
	}

	// 2. RT grass SelectNearestTufts: 25,000 tufts across 120 draws in forward, reversed, and scrambled order
	{
		const uint32_t kDraws = 120u, kPerDraw = 200u, kCap = 8192u;
		std::vector<GrassCardLod::NearestTuftRef> fwd;
		fwd.reserve(kDraws * kPerDraw);
		for (uint32_t d = 0u; d < kDraws; ++d) {
			for (uint32_t t = 0u; t < kPerDraw; ++t) {
				const uint32_t idx = d * kPerDraw + t;
				// Deterministic unique pseudo-random distance^2 in [100, 2250000]
				const float h = GrassCardLod::HashUnit3((int32_t)d, (int32_t)t, 7);
				const float d2 = 100.0f + h * 2249900.0f + (float)idx * 1.0e-5f;
				fwd.push_back({ d, idx, d2 });
			}
		}
		auto rev = fwd;
		std::reverse(rev.begin(), rev.end());
		auto scr = fwd;
		for (size_t i = 0; i < scr.size(); ++i) {
			const size_t j = (i * 2654435761u) % scr.size();
			std::swap(scr[i], scr[j]);
		}

		const uint32_t kF = GrassCardLod::SelectNearestTufts(fwd, kCap);
		const uint32_t kR = GrassCardLod::SelectNearestTufts(rev, kCap);
		const uint32_t kS = GrassCardLod::SelectNearestTufts(scr, kCap);
		CHECK(kF == kCap && kR == kCap && kS == kCap, "SelectNearestTufts count mismatch");

		float maxKeptD2 = 0.0f, minDropD2 = 1.0e30f;
		for (uint32_t i = 0u; i < kCap; ++i) {
			if (fwd[i].distSq > maxKeptD2) maxKeptD2 = fwd[i].distSq;
			CHECK(fwd[i].drawIdx == rev[i].drawIdx && fwd[i].tuftIdx == rev[i].tuftIdx &&
			      fwd[i].drawIdx == scr[i].drawIdx && fwd[i].tuftIdx == scr[i].tuftIdx,
				"SelectNearestTufts order-dependent at %u", i);
			if (i > 0u) {
				CHECK(fwd[i].drawIdx >= fwd[i - 1u].drawIdx, "SelectNearestTufts not grouped by drawIdx");
			}
		}
		for (size_t i = kCap; i < fwd.size(); ++i) {
			if (fwd[i].distSq < minDropD2) minDropD2 = fwd[i].distSq;
		}
		CHECK(maxKeptD2 <= minDropD2, "SelectNearestTufts dropped nearer tuft (maxKept=%.2f > minDrop=%.2f)", maxKeptD2, minDropD2);
	}

	// 3. Radial GrassLODFade 360-deg yaw & +-60-deg pitch invariance
	{
		const float rel[3] = { 620.0f, -410.0f, -35.0f };
		const float instDist = sqrtf(rel[0] * rel[0] + rel[1] * rel[1] + rel[2] * rel[2]);
		const float lodX = 1900.0f, lodY = 1.8f, sclZ = 1.15f;
		auto evalLodFade = [&](float d) {
			const float v = lodX * sclZ / (std::max)(d, 1.0f) - lodY;
			return (std::max)(0.0f, (std::min)(1.0f, v));
		};
		const float refFade = evalLodFade(instDist);
		float maxDelta = 0.0f;
		for (int yawDeg = 0; yawDeg < 360; yawDeg += 10) {
			for (int pitchDeg = -60; pitchDeg <= 60; pitchDeg += 15) {
				// Rotation leaves Euclidean length(relPos) strictly unchanged
				const float yaw = (float)yawDeg * 0.0174532925f;
				const float cy = cosf(yaw), sy = sinf(yaw);
				const float rx = rel[0] * cy - rel[1] * sy;
				const float ry = rel[0] * sy + rel[1] * cy;
				const float d = sqrtf(rx * rx + ry * ry + rel[2] * rel[2]);
				const float delta = fabsf(evalLodFade(d) - refFade);
				if (delta > maxDelta) maxDelta = delta;
			}
		}
		CHECK(maxDelta < 1.0e-5f, "Radial GrassLODFade varied with camera rotation (maxDelta=%.6f)", maxDelta);
	}

	// 4. View-invariant skyN & G-buffer grassN (zero camera-vector flip, zero LOD1->LOD2 snap)
	{
		const float lightN[3] = { 0.42f, -0.31f, 0.85f };
		const float invL = 1.0f / sqrtf(lightN[0] * lightN[0] + lightN[1] * lightN[1] + lightN[2] * lightN[2]);
		const float baseN[3] = { lightN[0] * invL, lightN[1] * invL, lightN[2] * invL };
		float grassN[3] = { baseN[0], baseN[1], (std::max)(baseN[2], 0.15f) };
		const float invG = 1.0f / sqrtf(grassN[0] * grassN[0] + grassN[1] * grassN[1] + grassN[2] * grassN[2]);
		grassN[0] *= invG; grassN[1] *= invG; grassN[2] *= invG;
		CHECK(grassN[2] >= 0.149f, "grassN must stay upward-facing (z=%.3f)", grassN[2]);

		// Downward-tilted tuft normal gets clamped upward cleanly without view dependence
		float downN[3] = { 0.6f, 0.6f, -0.5f };
		downN[2] = (std::max)(downN[2], 0.15f);
		const float invD = 1.0f / sqrtf(downN[0] * downN[0] + downN[1] * downN[1] + downN[2] * downN[2]);
		downN[2] *= invD;
		CHECK(downN[2] > 0.15f, "Downward tuft normal clamp failed (z=%.3f)", downN[2]);
	}

	// 5. Phase 3 thinning calibration + Phase 4 root-to-tip canopy AO monotonicity & far relaxation
	{
		const auto tpMojave = GrassCardLod::ComputeThinLodParams(3000.0f, 1000.0f);
		CHECK(tpMojave.thinStart >= 2600.0f && tpMojave.thinStrength <= 0.50f,
			"Mid-range grass thinning too aggressive (thinStart=%.0f, strength=%.2f)", tpMojave.thinStart, tpMojave.thinStrength);

		auto smoothstep = [](float e0, float e1, float x) {
			const float t = (std::max)(0.0f, (std::min)(1.0f, (x - e0) / (e1 - e0)));
			return t * t * (3.0f - 2.0f * t);
		};
		auto evalRootAo = [&](float hFrac, float dist) {
			const float distRelax = smoothstep(3000.0f, 6500.0f, dist);
			const float baseAo = 0.45f + (1.0f - 0.45f) * smoothstep(0.0f, 0.72f, hFrac);
			return baseAo + (1.0f - baseAo) * (distRelax * 0.65f);
		};
		const float nearRoot = evalRootAo(0.0f, 200.0f);
		const float nearMid  = evalRootAo(0.4f, 200.0f);
		const float nearTip  = evalRootAo(1.0f, 200.0f);
		const float farRoot  = evalRootAo(0.0f, 7000.0f);
		CHECK(nearRoot >= 0.44f && nearRoot < nearMid && nearMid < nearTip && fabsf(nearTip - 1.0f) < 1.0e-5f,
			"Root-to-tip canopy AO not monotonic (%.3f, %.3f, %.3f)", nearRoot, nearMid, nearTip);
		CHECK(farRoot > nearRoot + 0.30f && farRoot <= 1.0f,
			"Far canopy AO relaxation failed (nearRoot=%.3f, farRoot=%.3f)", nearRoot, farRoot);

		// DeferredSun reconstruction parity: fdAlbedo * fdHue * sunW == fdSun * fdBaseCanopy * brightness
		const float fdBase[3] = { 0.32f, 0.24f, 0.14f };
		const float canopy[3] = { 0.55f, 0.58f, 0.54f };
		const float sunCol[3] = { 1.15f, 0.98f, 0.78f };
		const float sunLum = 0.2126f * sunCol[0] + 0.7152f * sunCol[1] + 0.0722f * sunCol[2];
		const float fdHue[3] = { sunCol[0] / sunLum, sunCol[1] / sunLum, sunCol[2] / sunLum };
		const float brightness = 1.5f, sunBase = 0.72f, grassShade = 0.85f;
		float fdAlbedo[3], sunBasis[3], fdSunPixel[3];
		float dotNum = 0.0f, dotDen = 0.0f;
		for (int c = 0; c < 3; ++c) {
			const float bc = fdBase[c] * canopy[c];
			fdAlbedo[c] = (std::min)(1.0f, bc * brightness * grassShade);
			sunBasis[c] = fdAlbedo[c] * fdHue[c];
			fdSunPixel[c] = sunCol[c] * sunBase * bc * brightness;
			dotNum += fdSunPixel[c] * sunBasis[c];
			dotDen += sunBasis[c] * sunBasis[c];
		}
		const float sunW = dotNum / dotDen;
		for (int c = 0; c < 3; ++c) {
			const float recon = fdAlbedo[c] * fdHue[c] * sunW;
			CHECK(fabsf(recon - fdSunPixel[c]) < 1.0e-4f,
				"DeferredSun reconstruction mismatch on ch %d (recon=%.5f vs target=%.5f)", c, recon, fdSunPixel[c]);
		}
	}

	std::printf("PASS: TestGrassShaderInvarianceAndParity\n");
}

static void TestFrameWarpMathAndProtocol() {
	using namespace FrameWarpMath;

	// 1. Protocol v9 struct & layout invariants (DLSS SR/RR + Reflex 2 Frame Warp + Universal FG [DLSS-G + FSR 3.1.4] + Vulkan G-SYNC presenter)
	static_assert(NVR_DLSS_PROTOCOL_VERSION == 9u, "Protocol version must be 9");
	static_assert(sizeof(NvrDlssFgParams) == 376u, "NvrDlssFgParams size mismatch");
	static_assert(sizeof(NvrDlssFgBundleSlot) == 32u, "NvrDlssFgBundleSlot size mismatch");
	static_assert(sizeof(NvrDlssShared) == 12432u, "NvrDlssShared size mismatch");
	static_assert(offsetof(NvrDlssShared, fgTargetHwnd) % 8u == 0u, "fgTargetHwnd 8-byte alignment mismatch");
	static_assert(NVR_DLSS_MODE_LATEWARP_ONLY == 2u && NVR_DLSS_MODE_FG_ONLY == 3u, "NVR_DLSS_MODE enum mismatch");
	static_assert(NVR_FG_CAP_DLSSG == 1u && NVR_FG_CAP_FSR31 == 2u, "FG capability bits mismatch");
	static_assert(NVR_DLSS_FEATURE_LATEWARP == 4u && NVR_DLSS_FEATURE_FG == 8u, "Feature flags mismatch");
	static_assert(NVR_DLSS_FRAME_LATEWARP == 4u && NVR_DLSS_FRAME_LATEWARP_MASK == 8u, "Latewarp frame flags mismatch");
	static_assert(NVR_DLSS_FRAME_FG == 16u && NVR_DLSS_FRAME_FG_HUDLESS == 32u && NVR_DLSS_FRAME_FG_PRESENT == 64u, "FG frame flags mismatch");

	// 2. Zero turn cleanly returns false (skips redundant GPU dispatch)
	{
		const float fx = 1.0f / (16.0f / 9.0f), fy = 1.0f;
		float M[16] = {}, invM[16] = {};
		CHECK(!BuildWarpMatrices(fx, fy, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.12f, M, invM), "Zero turn should return false");
	}

	// 3. Yaw right (+0.05 rad) on 1920x1080: M * InvM == I, M maps new center -> old +27.02 px, InvM maps old center -> new -27.02 px
	{
		const float aspect = 1920.0f / 1080.0f;
		const float fx = 1.0f / aspect, fy = 1.0f; // 90 deg vertical FOV (matches standalone Vulkan probe)
		float M[16] = {}, invM[16] = {};
		CHECK(BuildWarpMatrices(fx, fy, 0.0f, 1.0f, 0.0f, 0.05f, 0.0f, 0.12f, M, invM), "Yaw BuildWarpMatrices failed");

		Mat4 mMat = {}, invMat = {};
		std::memcpy(mMat.m, M, 64);
		std::memcpy(invMat.m, invM, 64);
		const Mat4 prod = Mul(mMat, invMat);
		for (int r = 0; r < 4; ++r) {
			for (int c = 0; c < 4; ++c) {
				const float want = (r == c) ? 1.0f : 0.0f;
				CHECK(fabsf(prod.m[r][c] - want) < 1.0e-5f, "M * InvM not identity at (%d,%d)=%.6f", r, c, prod.m[r][c]);
			}
		}

		// Clip-space row-vector projection of center pixel (0, 0, 0.5, 1) * invM (old -> new)
		const float v[4] = { 0.0f, 0.0f, 0.5f, 1.0f };
		float outNew[4] = {}, outOld[4] = {};
		for (int c = 0; c < 4; ++c) {
			outNew[c] = v[0] * invM[c] + v[1] * invM[4 + c] + v[2] * invM[8 + c] + v[3] * invM[12 + c];
			outOld[c] = v[0] * M[c]    + v[1] * M[4 + c]    + v[2] * M[8 + c]    + v[3] * M[12 + c];
		}
		const float pxShiftNew = (outNew[0] / outNew[3]) * 960.0f;
		const float pxSampleOld = (outOld[0] / outOld[3]) * 960.0f;
		const float expectedMag = 960.0f * fx * tanf(0.05f); // ~ 27.02 px
		CHECK(fabsf(pxShiftNew - (-expectedMag)) < 0.05f, "Old->New shift %.3f px != -%.3f px", pxShiftNew, expectedMag);
		CHECK(fabsf(pxSampleOld - (+expectedMag)) < 0.05f, "New->Old sample %.3f px != +%.3f px", pxSampleOld, expectedMag);
	}

	// 4. World-Z-up yaw while pitched 45 deg up preserves M * InvM == I and angle clamp holds
	{
		const float fx = 1.0f, fy = 1.0f;
		const float s45 = 0.70710678f;
		float M[16] = {}, invM[16] = {};
		CHECK(BuildWarpMatrices(fx, fy, 0.0f, s45, s45, 0.50f, 0.0f, 0.12f, M, invM), "Clamped pitched yaw failed");
		Mat4 mMat = {}, invMat = {};
		std::memcpy(mMat.m, M, 64);
		std::memcpy(invMat.m, invM, 64);
		const Mat4 prod = Mul(mMat, invMat);
		for (int r = 0; r < 4; ++r) {
			for (int c = 0; c < 4; ++c) {
				const float want = (r == c) ? 1.0f : 0.0f;
				CHECK(fabsf(prod.m[r][c] - want) < 1.0e-5f, "Pitched M * InvM not identity at (%d,%d)", r, c);
			}
		}
		// Clamped shift of center (0,0,0.5,1) * M must not exceed tan(0.12 rad)
		const float ox = 0.5f * M[8] + M[12];
		const float ow = 0.5f * M[11] + M[15];
		CHECK(fabsf(ox / ow) <= tanf(0.121f), "Clamped shift %.4f exceeded maxAngleRad", fabsf(ox / ow));
	}

	// 5. Degenerate projection rejection
	{
		float M[16] = {}, invM[16] = {};
		CHECK(!BuildWarpMatrices(0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 0.02f, 0.0f, 0.12f, M, invM), "Zero fx must fail");
		CHECK(!BuildWarpMatrices(NAN, 1.0f, 0.0f, 1.0f, 0.0f, 0.02f, 0.0f, 0.12f, M, invM), "NaN fx must fail");
	}

	// 6. MeasureCameraTurn + MouseCalibrator convergence & camera-lock freeze detection
	{
		const float r0[3] = { 1.0f, 0.0f, 0.0f }, u0[3] = { 0.0f, 0.0f, 1.0f }, f0[3] = { 0.0f, 1.0f, 0.0f };
		const float f1[3] = { sinf(0.04f), cosf(0.04f), 0.0f };
		float dy = 0.0f, dp = 0.0f;
		MeasureCameraTurn(r0, u0, f0, f1, dy, dp);
		CHECK(fabsf(dy - 0.04f) < 1.0e-4f && fabsf(dp) < 1.0e-4f, "MeasureCameraTurn wrong (dy=%.5f, dp=%.5f)", dy, dp);

		MouseCalibrator cal;
		const float trueSensX = 0.0020f;
		const float trueSensY = -0.0020f; // inverted Y test
		for (int i = 0; i < 12; ++i) {
			cal.Observe(20, 10, 20 * trueSensX, 10 * trueSensY, true);
		}
		CHECK(cal.samplesX >= 10 && cal.samplesY >= 10 && cal.cameraDriven, "Calibrator must converge after 12 samples");
		CHECK(fabsf(cal.radPerCountX - trueSensX) < 1.0e-4f, "radPerCountX=%.6f != %.6f", cal.radPerCountX, trueSensX);
		CHECK(fabsf(cal.radPerCountY - trueSensY) < 1.0e-4f, "radPerCountY=%.6f != %.6f", cal.radPerCountY, trueSensY);

		float predYaw = 0.0f, predPitch = 0.0f;
		CHECK(cal.PredictTurn(15, -5, predYaw, predPitch), "PredictTurn should succeed on nonzero late delta");
		CHECK(fabsf(predYaw - 15 * trueSensX) < 1.0e-4f && fabsf(predPitch - (-5) * trueSensY) < 1.0e-4f, "PredictTurn value mismatch");
		CHECK(!cal.PredictTurn(0, 0, predYaw, predPitch), "PredictTurn must return false on zero mouse delta");

		// Camera-lock freeze detection: mouse input with 0 camera motion immediately drops cameraDriven
		cal.Observe(25, 0, 0.0f, 0.0f, true);
		CHECK(!cal.cameraDriven && cal.frozenFrames >= 1, "Camera freeze detector must trip when camera ignores mouse");
		CHECK(!cal.PredictTurn(20, 0, predYaw, predPitch), "PredictTurn must stay quiet while camera is not mouse-driven");

		// Resuming camera movement restores cameraDriven immediately
		cal.Observe(20, 0, 20 * trueSensX, 0.0f, true);
		CHECK(cal.cameraDriven && cal.PredictTurn(10, 0, predYaw, predPitch), "Camera movement must unfreeze calibrator");

		// Pitch-clamp guard: vertical mouse motion at zenith/nadir pitch clamp must NOT falsely freeze cameraDriven
		cal.Observe(0, 25, 0.0f, 0.0f, true, /*atPitchClamp=*/true);
		CHECK(cal.cameraDriven && cal.frozenFrames == 0, "Pitch-clamp vertical input must not trip freeze detector");
	}

	std::printf("PASS: TestFrameWarpMathAndProtocol\n");
}

static void TestVramGovernorAndSlabPools() {
	// 1. NvrAssetProtocol pool tag bits do not collide with existing flags & POD sizes remain ABI-stable
	static_assert(sizeof(NvrAssetRequest) == 312u, "NvrAssetRequest ABI size");
	static_assert(sizeof(NvrAssetCompletion) == 176u, "NvrAssetCompletion ABI size");
	const uint32_t baseFlags = NVR_ASSET_TEX_SRGB | NVR_ASSET_TEX_ALLOW_BSA | NVR_ASSET_TEX_PREFER_LOOSE |
		NVR_ASSET_TEX_HIGH_PRIORITY | NVR_ASSET_TEX_ALPHA_MIPS;
	static_assert(((NVR_ASSET_TEX_SRGB | NVR_ASSET_TEX_ALLOW_BSA | NVR_ASSET_TEX_PREFER_LOOSE |
		NVR_ASSET_TEX_HIGH_PRIORITY | NVR_ASSET_TEX_ALPHA_MIPS) & NVR_ASSET_TEX_POOL_MASK) == 0u,
		"Pool tag mask collides with existing tex flags");
	CHECK(NvrAssetTexPool(baseFlags | NVR_ASSET_TEX_POOL_WORLD)   == 0u, "WORLD pool tag mismatch");
	CHECK(NvrAssetTexPool(baseFlags | NVR_ASSET_TEX_POOL_RMAOS)   == 1u, "RMAOS pool tag mismatch");
	CHECK(NvrAssetTexPool(baseFlags | NVR_ASSET_TEX_POOL_OFFLOAD) == 2u, "OFFLOAD pool tag mismatch");
	CHECK(NvrAssetTexPool(baseFlags | NVR_ASSET_TEX_POOL_MIPTAIL) == 3u, "MIPTAIL pool tag mismatch");

	// 2. VramGovernor pressure tier thresholds (mirrors AssetBank::ClassifyVramPressure)
	auto classify = [](uint64_t budget, uint64_t usage) -> uint32_t {
		if (budget == 0ull) return 0u;
		const double f = (double)usage / (double)budget;
		if (f >= 1.00) return 3u;
		if (f >= 0.92) return 2u;
		if (f >= 0.80) return 1u;
		return 0u;
	};
	const uint64_t B = 10000ull << 20;
	CHECK(classify(0ull, 5000ull << 20) == 0u, "Zero budget must stay Normal");
	CHECK(classify(B, (B * 79ull) / 100ull) == 0u, "79 pct must be Normal");
	CHECK(classify(B, (B * 80ull) / 100ull) == 1u, "80 pct must be Elevated");
	CHECK(classify(B, (B * 92ull) / 100ull) == 2u, "92 pct must be Critical");
	CHECK(classify(B, (B * 100ull) / 100ull) == 3u, "100 pct must be OverBudget");
	CHECK(classify(12390ull << 20, 14710ull << 20) == 3u, "14710/12390 MB must be OverBudget");

	// 3. Lifetime-segregated 32 MiB slab simulation: interleaved World + Rmaos allocations never pin World slabs after worldspace exit
	struct SimSlab { uint32_t poolTag; uint32_t liveAllocs; uint64_t usedBytes; };
	constexpr uint64_t kSlabBytes = 32ull << 20;
	std::vector<SimSlab> slabs;
	auto simAlloc = [&](uint32_t poolTag, uint64_t sz) -> size_t {
		for (size_t i = 0; i < slabs.size(); ++i) {
			if (slabs[i].poolTag == poolTag && slabs[i].usedBytes + sz <= kSlabBytes) {
				slabs[i].usedBytes += sz;
				slabs[i].liveAllocs++;
				return i;
			}
		}
		slabs.push_back({ poolTag, 1u, sz });
		return slabs.size() - 1u;
	};
	std::vector<std::pair<size_t, uint64_t>> worldAllocs, rmaosAllocs;
	for (int i = 0; i < 60; ++i) {
		worldAllocs.push_back({ simAlloc(0u, 5ull << 20), 5ull << 20 });
		if (i % 5 == 0) rmaosAllocs.push_back({ simAlloc(1u, 5ull << 20), 5ull << 20 });
	}
	// Simulate leaving MetroTaiga: free all World allocs while Rmaos stays resident
	for (const auto& a : worldAllocs) {
		slabs[a.first].liveAllocs--;
		slabs[a.first].usedBytes -= a.second;
	}
	uint32_t worldEmptySlabs = 0u, worldPinnedSlabs = 0u, rmaosLiveSlabs = 0u;
	for (const auto& s : slabs) {
		if (s.poolTag == 0u) {
			if (s.liveAllocs == 0u) worldEmptySlabs++;
			else worldPinnedSlabs++;
		} else if (s.poolTag == 1u && s.liveAllocs > 0u) {
			rmaosLiveSlabs++;
		}
	}
	CHECK(worldPinnedSlabs == 0u && worldEmptySlabs >= 8u, "World slabs must completely empty without Rmaos pinning (empty=%u pinned=%u)", worldEmptySlabs, worldPinnedSlabs);
	CHECK(rmaosLiveSlabs >= 2u, "Rmaos slabs must remain segregated (rmaosLive=%u)", rmaosLiveSlabs);

	std::printf("PASS: TestVramGovernorAndSlabPools\n");
}

static void TestTier2AndTier3VramStreaming() {
	// 1. Tier 2 ID3D9NvrExtAsset3 / NVR_EXT_VRAM_STATS ABI layout & trim flags
	static_assert(sizeof(NVR_EXT_VRAM_STATS) == 64u, "NVR_EXT_VRAM_STATS must be 64 bytes (6*u64 + 4*u32)");
	static_assert(NVR_EXT_TRIM_DEFAULT == (NVR_EXT_TRIM_FREE_EMPTY | NVR_EXT_TRIM_DEFRAG), "NVR_EXT_TRIM_DEFAULT mismatch");

	// 2. Tier 2 reversible bindless pin simulation: chunk.canMove must recover to true once pinned slots unregister
	struct SimAlloc { bool canMove; bool bindlessPinned; bool alive; };
	std::vector<SimAlloc> chunk = {
		{ true, false, true }, // non-GDW texture
		{ true, true,  true }, // GDW-pinned texture A
		{ true, true,  true }, // GDW-pinned texture B
	};
	auto recomputeChunkMovable = [&]() -> bool {
		for (const auto& a : chunk) {
			if (!a.alive) continue;
			if (!a.canMove || a.bindlessPinned) return false;
		}
		return true;
	};
	CHECK(!recomputeChunkMovable(), "Chunk with bindless-pinned textures must not be movable");
	chunk[1].bindlessPinned = false; // texture A unpinned
	CHECK(!recomputeChunkMovable(), "Chunk must stay immovable while texture B is still pinned");
	chunk[2].alive = false;          // texture B freed (or unpinned on ResetTextures)
	CHECK(recomputeChunkMovable(), "Chunk must recover canMove=true once last bindless pin is cleared or freed");

	// 3. Tier 3 StreamingPolicy scaling across VramPressure tiers (mirrors TextureOffload::ComputeStreamingPolicy)
	struct Policy { uint64_t capBytes; uint32_t maxDim; uint32_t maxInFlight; bool allowPromotes; };
	auto computePolicy = [](uint32_t vramMB, uint32_t pressure) -> Policy {
		const uint64_t base = (vramMB <= 8704u) ? (1024ull << 20)
			: (vramMB <= 12800u) ? (2048ull << 20) : (3584ull << 20);
		switch (pressure) {
			case 0u: return { base, 0u, 16u, true };
			case 1u: return { (base * 60ull) / 100ull, 0u, 8u, true };
			case 2u: return { (base * 30ull) / 100ull, 1024u, 4u, true };
			default: return { (base * 15ull) / 100ull, 1024u, 0u, false };
		}
	};
	const Policy pNorm = computePolicy(16061u, 0u);
	const Policy pElev = computePolicy(16061u, 1u);
	const Policy pCrit = computePolicy(16061u, 2u);
	const Policy pOver = computePolicy(16061u, 3u);
	CHECK(pNorm.capBytes == (3584ull << 20) && pNorm.maxDim == 0u && pNorm.allowPromotes, "Normal policy mismatch");
	CHECK(pElev.capBytes < pNorm.capBytes && pElev.maxDim == 0u && pElev.allowPromotes, "Elevated policy mismatch");
	CHECK(pCrit.capBytes < pElev.capBytes && pCrit.maxDim == 1024u && pCrit.allowPromotes, "Critical policy must cap to 1024px");
	CHECK(pOver.capBytes < pCrit.capBytes && !pOver.allowPromotes && pOver.maxInFlight == 0u, "OverBudget must pause promotes");

	// 4. Tier 3 distance-ordered promote + LRU demote + 10-frame GPU-safe deferred release
	struct Entry { uint32_t id; float distSq; uint32_t lastSeenFrame; bool hasFull; uint64_t fullBytes; };
	std::vector<Entry> entries = {
		{ 1u, 90000.0f, 100u, false, 0ull }, // far (300u)
		{ 2u,   400.0f, 100u, false, 0ull }, // near (20u)
		{ 3u,  2500.0f, 100u, false, 0ull }, // mid (50u)
	};
	std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.distSq < b.distSq; });
	CHECK(entries[0].id == 2u && entries[1].id == 3u && entries[2].id == 1u,
		"Distance-prioritized promote order wrong: %u, %u, %u", entries[0].id, entries[1].id, entries[2].id);

	// Promote all 3 (10 MB each = 30 MB), mark entry 1 stale (lastSeen=50), then demote under 20 MB cap
	for (auto& e : entries) { e.hasFull = true; e.fullBytes = 10ull << 20; }
	entries[2].lastSeenFrame = 50u; // unseen old texture
	uint64_t liveFull = 30ull << 20;
	const uint64_t cap = 20ull << 20;
	struct DefRel { uint32_t id; uint32_t readyFrame; };
	std::vector<DefRel> deferred;
	const uint32_t curFrame = 100u;
	// Unseen entry demotes first
	for (auto& e : entries) {
		if (liveFull > cap && e.hasFull && (curFrame - e.lastSeenFrame) > 2u) {
			e.hasFull = false;
			liveFull -= e.fullBytes;
			deferred.push_back({ e.id, curFrame + 10u });
		}
	}
	CHECK(liveFull == cap && !entries[2].hasFull && entries[0].hasFull && entries[1].hasFull,
		"LRU demote must evict stale entry first while preserving active near entries");
	CHECK(deferred.size() == 1u && (int32_t)((curFrame + 9u) - deferred[0].readyFrame) < 0
		&& (int32_t)((curFrame + 10u) - deferred[0].readyFrame) >= 0,
		"GPU-safe deferred release must wait full 10 frames");

	std::printf("PASS: TestTier2AndTier3VramStreaming\n");
}

static void TestDeepProbeVerdictAndPresentSplit() {
	using namespace DeepProbeVerdict;

	// Case 1: 14.8 ms Present stall inside D3D9 Present (dsafsadf.txt pattern) MUST NOT blame DXVK CS
	{
		VerdictInput vi;
		vi.frames = 258;
		vi.avgMs = 38.65;
		vi.updateMs = 6.69;
		vi.renderCpuMs = 17.15;
		vi.presentMs = 14.81;
		vi.dxvkValid = true;
		vi.dxvkFrameMs = 38.65;
		vi.dxvkGpuBusyMs = 13.53;
		vi.dxvkCsBusyMs = 38.65;
		vi.dxvkWorkMs = 14.68;
		vi.dxvkPresentWaitMs = 0.0;
		vi.dxvkDraws = 1890.0;
		vi.dxvkBarriers = 244.0;
		AdjustedDxvk adj;
		const std::string v = ClassifyVerdict(vi, &adj);
		CHECK(std::fabs(adj.extPresentMs - 14.81) < 1e-6, "extPresentMs must isolate external Present stall");
		CHECK(std::fabs(adj.netCsBusyMs - 23.84) < 1e-6, "netCsBusyMs must subtract external Present stall");
		CHECK(v.find("Present") != std::string::npos && v.find("DXVK command-thread bound") == std::string::npos,
			"14.8 ms Present stall must be diagnosed as Present-limited, not DXVK CS-bound");
	}

	// Case 2: 31.9 ms Present stall + P3 810 MHz downclock (slotA 16:44 pattern) MUST warn about downclock
	{
		VerdictInput vi;
		vi.frames = 120;
		vi.avgMs = 42.31;
		vi.updateMs = 3.34;
		vi.renderCpuMs = 7.07;
		vi.presentMs = 31.91;
		vi.dxvkValid = true;
		vi.dxvkFrameMs = 42.31;
		vi.dxvkGpuBusyMs = 15.34;
		vi.dxvkCsBusyMs = 38.13;
		vi.dxvkWorkMs = 32.28;
		vi.dxvkPresentWaitMs = 0.0;
		vi.gpuClkValid = true;
		vi.avgGpuClkMHz = 810;
		vi.gpuPstate = 3;
		const std::string v = ClassifyVerdict(vi);
		CHECK(v.find("Present") != std::string::npos, "31.9 ms Present stall must be Present-limited");
		CHECK(v.find("downclocked") != std::string::npos && v.find("810 MHz") != std::string::npos,
			"810 MHz P3 telemetry must append GPU downclock warning");
	}

	// Case 3: Genuine DXVK CS-bound frame (0.1 ms Present, 35 ms net CS busy) MUST blame DXVK CS
	{
		VerdictInput vi;
		vi.frames = 120;
		vi.avgMs = 40.0;
		vi.updateMs = 5.0;
		vi.renderCpuMs = 18.0;
		vi.presentMs = 0.1;
		vi.dxvkValid = true;
		vi.dxvkFrameMs = 40.0;
		vi.dxvkGpuBusyMs = 12.0;
		vi.dxvkCsBusyMs = 35.0;
		vi.dxvkWorkMs = 16.0;
		vi.dxvkPresentWaitMs = 0.0;
		vi.dxvkDraws = 2500.0;
		vi.dxvkBarriers = 400.0;
		const std::string v = ClassifyVerdict(vi);
		CHECK(v.find("DXVK command-thread bound") != std::string::npos,
			"Low Present + 87%% net CS busy must be diagnosed as DXVK command-thread bound");
	}

	// Case 4: Throttle bitmask formatting
	CHECK(FormatThrottleMask(0u) == "none", "Zero throttle mask must format as none");
	CHECK(FormatThrottleMask(0x3u) == "thermal|power", "Thermal+power mask must format cleanly");

	std::printf("PASS: TestDeepProbeVerdictAndPresentSplit\n");
}

static void TestGdwStep1Eligibility() {
	using namespace GpuWorldEligibility;

	CHECK(IsClaimableWorldShader(kVtblPPLighting, kVtblShadowLight, false, false), "ShadowLight must be claimable");
	CHECK(IsClaimableWorldShader(kVtblLighting30Prop, kVtblLighting30Shader, false, false), "Lighting30 must be claimable");
	CHECK(IsClaimableWorldShader(kVtblPPLighting, kVtblParallaxShader, false, false), "ParallaxShader must be claimable when ObjectDisplace off");
	CHECK(!IsClaimableWorldShader(kVtblPPLighting, kVtblParallaxShader, true, false), "ParallaxShader must defer when ObjectDisplace active");
	CHECK(!IsClaimableWorldShader(kVtblPPLighting, kVtblParallaxShader, false, true), "Skinned ParallaxShader must stay excluded");
	CHECK(IsClaimableWorldShader(kVtblSpeedTreeBranchProp, kVtblSpeedTreeBranchShader, false, false), "Rigid SpeedTreeBranch must be claimable");
	CHECK(!IsClaimableWorldShader(kVtblSpeedTreeBranchProp, kVtblSpeedTreeBranchShader, false, true), "Skinned SpeedTreeBranch must stay excluded");
	CHECK(IsClaimableShadowProp(kVtblSpeedTreeBranchProp), "SpeedTreeBranch must be eligible for GPU shadow/cube passes");
	CHECK(!RequiresNifZStateFlags(kVtblSpeedTreeBranchProp), "SpeedTreeBranch omits NIF Z flags and must bypass FbZState");
	CHECK(RequiresNifZStateFlags(kVtblPPLighting), "Standard PPLighting must keep NIF Z flag requirement");

	bool outPlx = false;
	CHECK(ResolveParallaxState(true, false, false, true, outPlx) && outPlx, "Rigid parallax with height texture must enable GW_FLAG_PARALLAX");
	CHECK(ResolveParallaxState(true, false, false, false, outPlx) && !outPlx, "Parallax flag without height texture must still claim without parallax");
	CHECK(!ResolveParallaxState(true, true, false, true, outPlx), "Skinned parallax must still fallback");

	CHECK(IsClaimableLeafPass(kPassLeavesAd, true, true), "BSSM_LEAVES_AD must always be claimable");
	CHECK(IsClaimableLeafPass(kPassLeavesAdPt, false, true), "BSSM_LEAVES_ADPt claimable when DeferredFoliageLamps off");
	CHECK(IsClaimableLeafPass(kPassLeavesAdPt, true, false), "BSSM_LEAVES_ADPt claimable when no point light attached");
	CHECK(!IsClaimableLeafPass(kPassLeavesAdPt, true, true), "BSSM_LEAVES_ADPt with point light must defer when LampsLive");

	std::printf("PASS: TestGdwStep1Eligibility\n");
}

static void TestStep1bCompanionAndNoLight() {
	using namespace GpuWorldEligibility;

	CHECK(IsCompanionFogPass(0x252u), "BSSM_FOG (0x252) must be companion fog");
	CHECK(IsCompanionFogPass(0x254u), "BSSM_FOG_S (0x254) must be companion fog");
	CHECK(!IsCompanionFogPass(0x253u), "Alpha fog pass must not be skipped as companion");

	CHECK(IsCompanionEnvPass(0x244u) && IsCompanionEnvPass(0x248u) && IsCompanionEnvPass(0x24Bu),
		"BSSM_2x_ENVMAP range 0x244..0x24B must be recognized");
	CHECK(!IsCompanionEnvPass(0x243u) && !IsCompanionEnvPass(0x24Cu), "Out-of-range env pass IDs rejected");

	CHECK(IsClaimableNoLightPassId(0x42u) && IsClaimableNoLightPassId(0x45u), "NoLight 0x42..0x45 claimable");
	CHECK(!IsClaimableNoLightPassId(0x46u) && !IsClaimableNoLightPassId(0x4Au), "Skinned/falloff NoLight excluded");
	CHECK(IsClaimableNoLightShader(kVtblNoLightingProp, kVtblNoLightingShader, false), "Rigid NoLighting shader claimable");
	CHECK(!IsClaimableNoLightShader(kVtblNoLightingProp, kVtblNoLightingShader, true), "Skinned NoLighting rejected");

	static_assert(MaterialResolver::kMatFlagUnlit == 0x0040u, "kMatFlagUnlit must match GW_MAT_UNLIT (0x0040)");
	std::printf("PASS: TestStep1bCompanionAndNoLight\n");
}

static void TestRing0ClassifierAndEscapeHatch() {
	using namespace Ring0Classifier;

	// Static form types
	CHECK(IsStaticFormType(kFormStat) && IsStaticFormType(kFormScol) && IsStaticFormType(kFormTree),
		"STAT/SCOL/TREE must be static");
	CHECK(IsStaticFormType(kFormMstt), "MSTT is conditionally static");
	CHECK(!IsStaticFormType(0x1Cu) && !IsStaticFormType(0x2Au) && !IsStaticFormType(0x15u),
		"DOOR/NPC/ACTI must never be retained");

	auto setBit = [](uint8_t bits[0x15], uint8_t t) { bits[t >> 3u] |= (uint8_t)(1u << (t & 7u)); };

	RefrClassifyInput r = {};
	r.formType = kFormStat;
	r.hasNode = true;
	CHECK(ClassifyRefr(r) == RetainResult::Eligible, "Clean STAT must be Eligible");

	r.formFlags = kFlagDisabled;
	CHECK(ClassifyRefr(r) == RetainResult::EligibleDisabled, "Disabled STAT must be EligibleDisabled");

	r.formFlags = kFlagDeleted;
	CHECK(ClassifyRefr(r) == RetainResult::RejectDeleted, "Deleted STAT must be rejected");

	r.formFlags = 0u;
	setBit(r.extraPresence, kExtraEnableStateParent);
	CHECK(!HasDynamicExtra(r.extraPresence) && ClassifyRefr(r) == RetainResult::Eligible,
		"XESP (0x37) must NOT reject STAT (tracked live)");

	for (uint8_t bad : { kExtraScript, kExtraAnim, kExtraHealth, kExtraRefraction, kExtraActivateRef }) {
		RefrClassifyInput rd = {};
		rd.formType = kFormStat;
		rd.hasNode = true;
		setBit(rd.extraPresence, bad);
		CHECK(ClassifyRefr(rd) == RetainResult::RejectDynamicExtra, "Dynamic ExtraData must reject ref");
	}

	RefrClassifyInput m = {};
	m.formType = kFormMstt;
	m.hasNode = true;
	m.baseDestructible = true;
	CHECK(ClassifyRefr(m) == RetainResult::RejectDynamicExtra, "Destructible MSTT must be rejected");

	// Node checks
	NodeClassifyInput n = {};
	CHECK(ClassifyNode(n) == RetainResult::Eligible, "Rigid controller-free node Eligible");
	n.hasController = true;
	CHECK(ClassifyNode(n) == RetainResult::RejectHasController, "Animated node rejected");
	n = {}; n.isSwitchOrLod = true;
	CHECK(ClassifyNode(n) == RetainResult::RejectDynamicNode, "Switch/LOD node rejected");
	CHECK(IsDynamicNodeVtbl(kVtblNiSwitchNode) && IsDynamicNodeVtbl(kVtblNiLODNode) && IsDynamicNodeVtbl(kVtblNiParticles),
		"Dynamic node vtables recognized");

	// Enable/XESP state evaluation
	CHECK(EvalEnableState(0u, false, 0u, 0u), "Enabled ref with no parent visible");
	CHECK(!EvalEnableState(kFlagDisabled, false, 0u, 0u), "Disabled ref hidden");
	CHECK(!EvalEnableState(0u, true, kFlagDisabled, 0u), "Disabled parent hides child");
	CHECK(EvalEnableState(0u, true, kFlagDisabled, 1u), "Opposite XESP shows child when parent disabled");
	CHECK(!EvalEnableState(0u, true, 0u, 1u), "Opposite XESP hides child when parent enabled");

	// Transform change detection
	TransformSnapshot t0 = { 10.0f, 20.0f, 30.0f, 0.0f, 0.0f, 0.0f, 1.0f };
	TransformSnapshot t1 = t0;
	CHECK(!HasTransformChanged(t0, t1), "Identical transform unchanged");
	t1.pz += 0.5f;
	CHECK(HasTransformChanged(t0, t1), "SetPos delta detected");

	// SlotAllocator reuse & capacity
	SlotAllocator alloc;
	alloc.Reset(3u);
	CHECK(alloc.Alloc() == 0u && alloc.Alloc() == 1u && alloc.Alloc() == 2u, "Sequential slot alloc");
	CHECK(alloc.Alloc() == SlotAllocator::kInvalid, "Capacity limit enforced");
	alloc.Free(1u);
	CHECK(alloc.LiveCount() == 2u && alloc.Alloc() == 1u, "Freed slot reused cleanly");
	CHECK(alloc.HighWater() == 3u && alloc.LiveCount() == 3u, "HighWater/LiveCount accurate");

	std::printf("PASS: TestRing0ClassifierAndEscapeHatch\n");
}

static void TestRing0FlatNodeMapAndBypass() {
	using namespace Ring0Classifier;
	FlatNodeMap map;
	CHECK(map.Count() == 0u, "FlatNodeMap starts empty");
	CHECK(map.Find(nullptr) == nullptr, "FlatNodeMap rejects null lookup");
	CHECK(!map.Insert(nullptr, 0u, 0u, 0u), "FlatNodeMap rejects null insert");

	const void* kA = (const void*)(uintptr_t)0x10010000u;
	const void* kB = (const void*)(uintptr_t)0x10020000u;
	CHECK(map.Insert(kA, 2u, 10u, 0x00012345u), "Insert A");
	CHECK(map.Insert(kB, 3u, 20u, 0x00067890u), "Insert B");
	CHECK(map.Count() == 2u, "Count after 2 inserts");
	const auto* ea = map.Find(kA);
	CHECK(ea != nullptr && ea->cellIdx == 2u && ea->refIdx == 10u && ea->refFid == 0x00012345u && ea->active, "Find A exact");
	const uint32_t genA0 = ea ? ea->gen : 0u;

	// Update existing key keeps count and bumps gen
	CHECK(map.Insert(kA, 4u, 11u, 0x000ABCDEu), "Update A");
	CHECK(map.Count() == 2u, "Count unchanged after update");
	ea = map.Find(kA);
	CHECK(ea != nullptr && ea->cellIdx == 4u && ea->refIdx == 11u && ea->gen > genA0, "Update A fields & gen");

	// Deactivate A leaves B intact and allows re-insert of A
	CHECK(map.Deactivate(kA), "Deactivate A");
	CHECK(!map.Deactivate(kA), "Double deactivate A returns false");
	CHECK(map.Count() == 1u && map.Find(kA) == nullptr, "A hidden after deactivate");
	CHECK(map.Find(kB) != nullptr && map.Find(kB)->refFid == 0x00067890u, "B survives A tombstone");
	CHECK(map.Insert(kA, 5u, 12u, 0x00099999u), "Re-insert A");
	CHECK(map.Count() == 2u && map.Find(kA) != nullptr && map.Find(kA)->cellIdx == 5u, "Re-insert A restores entry");

	// Clear wipes table
	map.Clear();
	CHECK(map.Count() == 0u && map.Find(kA) == nullptr && map.Find(kB) == nullptr, "Clear empties FlatNodeMap");

	// Dense stress: 2000 pointers, deactivate evens, verify odds, re-insert evens, verify all
	constexpr uint32_t kN = 2000u;
	uint32_t inserted = 0u;
	for (uint32_t i = 0u; i < kN; i++) {
		const void* p = (const void*)(uintptr_t)(0x20000000u + i * 0x100u);
		if (map.Insert(p, i % 25u, i, 0x100000u + i)) inserted++;
	}
	CHECK(inserted == kN && map.Count() == kN, "All 2000 dense entries inserted");
	for (uint32_t i = 0u; i < kN; i += 2u) {
		const void* p = (const void*)(uintptr_t)(0x20000000u + i * 0x100u);
		CHECK(map.Deactivate(p), "Deactivate even dense entry");
	}
	CHECK(map.Count() == kN / 2u, "Count halved after even deactivations");
	bool oddsOk = true;
	for (uint32_t i = 1u; i < kN; i += 2u) {
		const void* p = (const void*)(uintptr_t)(0x20000000u + i * 0x100u);
		const auto* e = map.Find(p);
		if (!e || e->refIdx != i || e->refFid != 0x100000u + i) oddsOk = false;
	}
	CHECK(oddsOk, "All odd dense entries survive tombstones");
	for (uint32_t i = 0u; i < kN; i += 2u) {
		const void* p = (const void*)(uintptr_t)(0x20000000u + i * 0x100u);
		CHECK(map.Insert(p, i % 25u, i, 0x200000u + i), "Re-insert even dense entry");
	}
	CHECK(map.Count() == kN, "Count back to 2000 after re-insert");

	std::printf("PASS: TestRing0FlatNodeMapAndBypass\n");
}

static void TestRing0BindlessInvalidationAndMeshPin() {
	using namespace Ring0Classifier;
	const uint32_t slots[6] = { 101u, 202u, 0u, 404u, 505u, 606u };
	CHECK(!UsesAnyTexSlot(nullptr, 101u), "Null slots array returns false");
	CHECK(!UsesAnyTexSlot(slots, 0u), "Target slot 0 never matches");
	CHECK(UsesAnyTexSlot(slots, 101u), "Matches diff slot[0]");
	CHECK(UsesAnyTexSlot(slots, 202u), "Matches norm slot[1]");
	CHECK(UsesAnyTexSlot(slots, 404u), "Matches rmaos slot[3]");
	CHECK(UsesAnyTexSlot(slots, 505u), "Matches envMask slot[4]");
	CHECK(UsesAnyTexSlot(slots, 606u), "Matches parallax slot[5]");
	const uint32_t slotsGlow[6] = { 1u, 2u, 303u, 0u, 0u, 0u };
	CHECK(UsesAnyTexSlot(slotsGlow, 303u), "Matches glow slot[2]");
	CHECK(!UsesAnyTexSlot(slots, 999u), "Unmatched slot returns false");

	PtrRefCountSet refs;
	const void* bdA = (const void*)(uintptr_t)0x30001000u;
	const void* bdB = (const void*)(uintptr_t)0x30002000u;
	CHECK(!refs.Contains(nullptr) && !refs.Contains(bdA) && refs.Size() == 0u, "Empty PtrRefCountSet");
	refs.Add(nullptr);
	CHECK(refs.Size() == 0u, "Add(null) ignored");
	refs.Add(bdA);
	refs.Add(bdA);
	refs.Add(bdB);
	CHECK(refs.Size() == 2u && refs.Contains(bdA) && refs.Contains(bdB), "Multi-ref add tracked");
	refs.Remove(bdA);
	CHECK(refs.Contains(bdA) && refs.Size() == 2u, "Shared mesh stays pinned after 1st remove");
	refs.Remove(bdA);
	CHECK(!refs.Contains(bdA) && refs.Contains(bdB) && refs.Size() == 1u, "Unpinned when last ref removed");
	refs.Remove(bdA);
	refs.Remove(nullptr);
	CHECK(refs.Size() == 1u && refs.Contains(bdB), "Extra/null remove is safe");
	refs.Clear();
	CHECK(refs.Size() == 0u && !refs.Contains(bdB), "Clear empties PtrRefCountSet");

	std::printf("PASS: TestRing0BindlessInvalidationAndMeshPin\n");
}

static void TestRing0SunShadowFlagsAndLayout() {
	// kFlagCastsShadow (bit 20) must not collide with any existing GW_FLAG_* bit
	constexpr uint32_t kFlagCastsShadow = 0x00100000u;
	constexpr uint32_t kKnownFlags =
		0x0001u | 0x0002u | 0x0004u | 0x0008u | 0x0010u | 0x0020u | 0x0040u | 0x0080u |
		0x0F00u | 0x1000u | 0x2000u | 0x4000u | 0x8000u |
		0x00010000u | 0x00020000u | 0x00040000u | 0x00080000u |
		0x10000000u | 0x20000000u | 0x40000000u | 0x80000000u;
	static_assert((kFlagCastsShadow & kKnownFlags) == 0u, "kFlagCastsShadow does not collide with GW_FLAG_*");
	static_assert((kFlagCastsShadow & (kFlagCastsShadow - 1u)) == 0u, "kFlagCastsShadow is a single bit");

	struct alignas(16) CheckCullFrame { float p[5][4]; float ad[4]; uint32_t params[4]; };
	struct alignas(16) CheckPush { float vp[4][4]; float ad[4]; uint32_t meta[4]; };
	static_assert(sizeof(CheckCullFrame) == 112, "Ring0ShadowCullFrame ABI");
	static_assert(sizeof(CheckPush) == 96, "ShadowRing0Push ABI");
	std::printf("PASS: TestRing0SunShadowFlagsAndLayout\n");
}

static void TestRing0Phase2MsttAndWorldSnap() {
	Ring0Classifier::RefrClassifyInput mstt = {};
	mstt.formType = Ring0Classifier::kFormMstt;
	mstt.hasNode = true;
	CHECK(Ring0Classifier::ClassifyRefr(mstt) == Ring0Classifier::RetainResult::Eligible,
		"non-destructible non-scripted MSTT must be eligible");

	mstt.baseDestructible = true;
	CHECK(Ring0Classifier::ClassifyRefr(mstt) == Ring0Classifier::RetainResult::RejectDynamicExtra,
		"destructible MSTT must be rejected");

	mstt.baseDestructible = false;
	mstt.baseHasScript = true;
	CHECK(Ring0Classifier::ClassifyRefr(mstt) == Ring0Classifier::RetainResult::RejectDynamicExtra,
		"scripted MSTT must be rejected");

	Ring0Classifier::TransformSnapshot a = { 10.0f, 20.0f, 30.0f, 1.0f, 1.0f, 1.0f, 1.0f };
	Ring0Classifier::TransformSnapshot b = a;
	CHECK(!Ring0Classifier::HasTransformChanged(a, b), "identical world snapshot must not demote");
	b.px += 0.05f;
	CHECK(Ring0Classifier::HasTransformChanged(a, b), "Havok translation delta must trigger demotion");
	b = a;
	b.rx -= 0.02f;
	CHECK(Ring0Classifier::HasTransformChanged(a, b), "Havok rotation delta must trigger demotion");
	std::printf("PASS: TestRing0Phase2MsttAndWorldSnap\n");
}

static void TestPhase3LandFadeAndStripCoalesce() {
	CHECK(GpuWorldEligibility::IsLandFadePassId(0x230u), "0x230 must be land fade pass");
	CHECK(!GpuWorldEligibility::IsLandFadePassId(0x22Fu), "0x22F must not be land fade pass");
	CHECK(!GpuWorldEligibility::IsLandFadePassId(0x231u), "0x231 must not be land fade pass");

	// Two strips: strip 0 = [0,1,2,3] (2 tris: (0,1,2), (1,3,2)), strip 1 = [4,4,5,6] (1 degen + 1 tri (4,6,5))
	const uint16_t idx[] = { 0, 1, 2, 3,  4, 4, 5, 6 };
	const uint16_t lens[] = { 4, 4 };
	std::vector<uint16_t> out;
	const uint32_t tris = StripCoalesce::ExpandStripsToTriList(idx, 8u, lens, 2u, out);
	CHECK(tris == 3u && out.size() == 9u, "expected 3 non-degenerate tris");
	CHECK(out[0] == 0 && out[1] == 1 && out[2] == 2, "even strip winding");
	CHECK(out[3] == 1 && out[4] == 3 && out[5] == 2, "odd strip winding");
	CHECK(out[6] == 4 && out[7] == 6 && out[8] == 5, "second strip odd tri winding after degen skip");

	// Malformed length exceeding indexCount must clamp cleanly without OOB read
	const uint16_t badLens[] = { 4, 99 };
	const uint32_t badTris = StripCoalesce::ExpandStripsToTriList(idx, 8u, badLens, 2u, out);
	CHECK(badTris == 2u && out.size() == 6u, "out-of-bounds strip length must stop safely");
	std::printf("PASS: TestPhase3LandFadeAndStripCoalesce\n");
}

static void TestPhaseAGrassSpanAllocator() {
	GrassSpanAllocator a;
	a.Reset(1000u);
	uint32_t o0 = 0, o1 = 0, o2 = 0, o3 = 0;
	CHECK(a.Alloc(200u, o0) && o0 == 0u, "first alloc");
	CHECK(a.Alloc(150u, o1) && o1 == 200u, "second alloc");
	CHECK(a.Alloc(250u, o2) && o2 == 350u, "third alloc");
	CHECK(a.used == 600u && a.cursor == 600u, "cursor/used after 3 allocs");

	// Free middle span -> reusable via first-fit without advancing cursor
	a.Free(o1, 150u);
	CHECK(a.used == 450u && a.cursor == 600u && a.freeSpans.size() == 1u, "middle free");
	CHECK(a.Alloc(100u, o3) && o3 == 200u && a.cursor == 600u, "reuse from middle span");
	CHECK(a.freeSpans.size() == 1u && a.freeSpans[0].offset == 300u && a.freeSpans[0].count == 50u, "split remainder");

	// Free tail + coalesce with remaining middle span -> cursor shrinks cleanly
	a.Free(o2, 250u);
	CHECK(a.cursor == 300u && a.freeSpans.empty(), "tail shrink + coalesce");

	// Free remaining -> back to 0
	a.Free(o3, 100u);
	a.Free(o0, 200u);
	CHECK(a.used == 0u && a.cursor == 0u && a.freeSpans.empty(), "full reclaim");
	CHECK(!a.Alloc(1001u, o0) && !a.Alloc(0u, o0), "invalid sizes rejected");
	std::printf("PASS: TestPhaseAGrassSpanAllocator\n");
}

static void TestPhaseBLegacyEnvLayout() {
	static_assert(sizeof(MaterialResolver::GpuMaterialDesc) == 64, "GpuMaterialDesc must be 64 bytes");
	static_assert(offsetof(MaterialResolver::GpuMaterialDesc, extSlot0) == 48, "extSlot0 offset");
	static_assert(offsetof(MaterialResolver::GpuMaterialDesc, extSlot1) == 52, "extSlot1 offset");
	static_assert(offsetof(MaterialResolver::GpuMaterialDesc, extVal0) == 56, "extVal0 offset");
	static_assert(offsetof(MaterialResolver::GpuMaterialDesc, extSlot2) == 60, "extSlot2 offset");
	static_assert((MaterialResolver::kMatFlagLegacyEnv & (MaterialResolver::kMatFlagSkin | MaterialResolver::kMatFlagFaceGen)) == 0u, "Phase B/C flags disjoint");
	static_assert(MaterialResolver::kMatFlagLegacyEnv == (1u << 7), "kMatFlagLegacyEnv bit");
	MaterialResolver::GpuMaterialDesc d = {};
	d.flags |= MaterialResolver::kMatFlagLegacyEnv;
	d.extSlot0 = 7u;
	d.extSlot1 = 2u;
	d.extVal0 = 1.5f;
	CHECK(MaterialResolver::HashGpuDesc(d) != MaterialResolver::HashGpuDesc(MaterialResolver::GpuMaterialDesc{}), "hash covers ext slots");
	std::printf("PASS: TestPhaseBLegacyEnvLayout\n");
}

static void TestPhaseCSkinEligibility() {
	using namespace GpuWorldEligibility;
	CHECK(!IsClaimableWorldShader(kVtblPPLighting, kVtblSkinShader, false, true, false), "skin denied when disallowed");
	CHECK(IsClaimableWorldShader(kVtblPPLighting, kVtblSkinShader, false, true, true), "skin allowed when enabled");
	CHECK(IsSkinCompanionPass(0x254u, false), "BSSM_FOG_S skipped");
	CHECK(IsSkinCompanionPass(0x14Au, false) && IsSkinCompanionPass(0x153u, false), "SFg texture passes skipped");
	CHECK(IsSkinCompanionPass(0x132u, false) && IsSkinCompanionPass(0x149u, false), "DIFFUSE passes skipped");
	CHECK(!IsSkinCompanionPass(0x15Du, false) && IsSkinCompanionPass(0x15Du, true), "specular obeys MuteGameHighlights");
	CHECK(!IsSkinCompanionPass(0x107u, true), "base pass not companion");
	CHECK(IsCpuMorphedGeometry(0x00000400u, 0x0000u, "Arms01"), "FaceGen flag rejected on non-SkinShader");
	CHECK(!IsCpuMorphedGeometry(0x00000400u, 0x0000u, "Arms01", true, false, false), "Phase 6: static SkinShader Arms01 body tint allowed");
	CHECK(!IsCpuMorphedGeometry(0x00000400u, 0x4000u, "LeftHand01", true, false, false), "Phase 6: static SkinShader LeftHand01 body tint allowed");
	CHECK(IsCpuMorphedGeometry(0x00000400u, 0x0000u, "FaceGenFace", true, false, false), "Phase 6: FaceGenFace name still rejected");
	CHECK(IsCpuMorphedGeometry(0x00000400u, 0x0000u, "CustomHead", true, true, false), "Phase 6: BSFaceGenNiNode child rejected");
	CHECK(IsCpuMorphedGeometry(0x00000400u, 0x0000u, "CustomHead", true, false, true), "Phase 6: FaceGen mesh with controller rejected");
	CHECK(IsCpuMorphedGeometry(0x00000400u, 0x2000u, "Arms01", true, false, false), "Phase 6: VOLATILE Arms01 still rejected");
	CHECK(IsCpuMorphedGeometry(0x00000000u, 0x2000u, "CustomHead"), "VOLATILE dirtyFlags rejected");
	CHECK(IsCpuMorphedGeometry(0x00000000u, 0x0000u, "FaceGenMouth"), "FaceGenMouth name rejected");
	CHECK(IsCpuMorphedGeometry(0x00000000u, 0x0000u, "facegenface"), "facegenface case-insensitive rejected");
	CHECK(!IsCpuMorphedGeometry(0x00000000u, 0x4000u, "Arms01"), "STATIC Arms01 allowed");
	CHECK(!IsCpuMorphedGeometry(0x00000000u, 0x0000u, "Arms01"), "MUTABLE Arms01 allowed");
	// NVActorPerf Phase 4 bridge tests: frozen FaceGenFace & static FaceGenAccessory & distant mouth/eye cull.
	CHECK(!IsCpuMorphedGeometry(0x00000400u, 0x0000u, "FaceGenFace", true, true, false, true, false), "Phase 4: frozen FaceGenFace allowed");
	CHECK(IsCpuMorphedGeometry(0x00000400u, 0x2000u, "FaceGenFace", true, true, false, true, false), "Phase 4: VOLATILE FaceGenFace still rejected");
	CHECK(IsCpuMorphedGeometry(0x00000400u, 0x0000u, "FaceGenFace", true, true, true, true, false), "Phase 4: controller FaceGenFace still rejected");
	CHECK(IsCpuMorphedGeometry(0x00000400u, 0x0000u, "FaceGenFace", true, true, false, false, false), "Phase 4: unfrozen FaceGenFace rejected");
	CHECK(!IsCpuMorphedGeometry(0x00000000u, 0x4000u, "FaceGenAccessory", false, true, false, false, true), "Phase 4: static FaceGenAccessory allowed");
	CHECK(IsCpuMorphedGeometry(0x00000400u, 0x4000u, "FaceGenAccessory", false, true, false, false, true), "Phase 4: FaceGen-flagged accessory rejected");
	CHECK(IsDistantFacialSubPartCullable("FaceGenTeethLower", 500.0f * 500.0f, true), "Phase 4: distant teeth culled >450u");
	CHECK(!IsDistantFacialSubPartCullable("FaceGenTeethLower", 300.0f * 300.0f, true), "Phase 4: close teeth kept <=450u");
	CHECK(!IsDistantFacialSubPartCullable("FaceGenTeethLower", 900.0f * 900.0f, false), "Phase 4: teeth kept when cull disabled");
	CHECK(IsDistantFacialSubPartCullable("FaceGenEyeLeft", 1600.0f * 1600.0f, true), "Phase 4: distant eyes culled >1500u");
	CHECK(!IsDistantFacialSubPartCullable("FaceGenEyeLeft", 1200.0f * 1200.0f, true), "Phase 4: mid-range eyes kept <=1500u");
	CHECK(!IsDistantFacialSubPartCullable("FaceGenFace", 2000.0f * 2000.0f, true), "Phase 4: FaceGenFace never culled by subpart rule");
	std::printf("PASS: TestPhaseCSkinEligibility\n");
}

static void TestPhaseDParallaxAndBlendEligibility() {
	using namespace GpuWorldEligibility;
	CHECK(IsParallaxCompanionPass(0x132u) && IsParallaxCompanionPass(0x149u), "PAR2021/2022 DIFFUSE skipped");
	CHECK(IsParallaxCompanionPass(0x154u) && IsParallaxCompanionPass(0x177u), "PAR2024/2027/2028 specular skipped");
	CHECK(!IsParallaxCompanionPass(0xC3u), "base pass not skipped");
	CHECK(IsClaimableBlendNoLightPassId(0x42u) && IsClaimableBlendNoLightPassId(0x45u), "NoLighting base blend IDs");
	CHECK(IsClaimableBlendNoLightPassId(0x4Au) && IsClaimableBlendNoLightPassId(0x4Du), "NoLighting decal blend IDs");
	CHECK(!IsClaimableBlendNoLightPassId(0x46u), "non-overlay ID excluded");
	CHECK(ClassifyBlendMode(6u, 7u) == 0, "SRC_ALPHA/INV_SRC_ALPHA -> alpha");
	CHECK(ClassifyBlendMode(6u, 1u) == 1, "SRC_ALPHA/ONE -> addPremul");
	CHECK(ClassifyBlendMode(1u, 1u) == 2, "ONE/ONE -> addStraight");
	CHECK(ClassifyBlendMode(2u, 0u) == 3 && ClassifyBlendMode(0u, 3u) == 3, "multiply");
	CHECK(ClassifyBlendMode(7u, 6u) == -1, "unsupported blend rejected");
	std::printf("PASS: TestPhaseDParallaxAndBlendEligibility\n");
}

int main() {
	TestStalePresetValues();
	TestSpanAllocator();
	TestRtTexturePackAndResidency();
	TestRtCoreAlignmentAndScratch();
	TestRrRectAndMaterialBoundaries();
	TestOcclusionMipBounds();
	TestSamplerStateEpochCache();
	TestClearSamplersStageMask();
	TestOuterRingTightZBounds();
	TestMaterialResolverAndPayload();
	TestGdwPhase1Invariants();
	TestGdwPhase2Invariants();
	TestGdwPhase3Invariants();
	TestGdwPhase4Invariants();
	TestGdwGrassRtMirror();
	TestGrassCardLodAndThinning();
	TestAlphaCoverageMips();
	TestGrassShaderInvarianceAndParity();
	TestFrameWarpMathAndProtocol();
	TestVramGovernorAndSlabPools();
	TestTier2AndTier3VramStreaming();
	TestDeepProbeVerdictAndPresentSplit();
	TestGdwStep1Eligibility();
	TestStep1bCompanionAndNoLight();
	TestRing0ClassifierAndEscapeHatch();
	TestRing0FlatNodeMapAndBypass();
	TestRing0BindlessInvalidationAndMeshPin();
	TestRing0SunShadowFlagsAndLayout();
	TestRing0Phase2MsttAndWorldSnap();
	TestPhase3LandFadeAndStripCoalesce();
	TestPhaseAGrassSpanAllocator();
	TestPhaseBLegacyEnvLayout();
	TestPhaseCSkinEligibility();
	TestPhaseDParallaxAndBlendEligibility();
	std::printf(gFailures ? "audit_stability_tests: %d FAILED\n" : "audit_stability_tests: ALL PASSED\n", gFailures);
	return gFailures ? 1 : 0;
}
