#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>

#include "MaterialRules.h"

// Canonical material resolution shared across D3D9 forward/deferred hooks, GpuDrivenWorld,
// OuterRingLod, and MaterialEditor so every backend produces identical PBR material parameters.
namespace MaterialResolver {

	enum class MetalMode : uint8_t {
		Off          = 0u,
		Guess        = 1u,
		Mask         = 2u,
		Full         = 3u,
		UnruledGuess = 4u,
	};

	constexpr uint32_t kMatFlagHasRule           = 1u << 0;
	constexpr uint32_t kMatFlagUseEnvMap         = 1u << 1;
	constexpr uint32_t kMatFlagRmaosMetalFromMap = 1u << 2;
	constexpr uint32_t kMatFlagReplaceAuthored   = 1u << 3;
	constexpr uint32_t kMatFlagRuleReflective    = 1u << 4;
	constexpr uint32_t kMatFlagHasCoat           = 1u << 5;
	constexpr uint32_t kMatFlagUnlit             = 1u << 6;
	constexpr uint32_t kMatFlagLegacyEnv         = 1u << 7;
	constexpr uint32_t kMatMetalModeShift        = 8u; // bits 8..11
	constexpr uint32_t kMatFlagSkin              = 1u << 12;
	constexpr uint32_t kMatFlagFaceGen           = 1u << 13;

	struct alignas(16) GpuMaterialDesc {
		uint32_t rmaosSlot;     // bindless slot of _rmaos.dds (0 = none)
		uint32_t envMaskSlot;   // bindless slot of _m mask (0 = none)
		uint32_t coatSlot;      // bindless slot of _coat.dds (0 = none)
		uint32_t flags;         // kMatFlag* | (metalMode << kMatMetalModeShift)
		float    roughMin;      // < 0 = none
		float    roughMax;
		float    metalStrength; // MaterialRules metal strength (0..1)
		float    envScale;      // clamped(fEnvMapScale, 0..4) * envAmount
		float    envNoMask;     // EnvData::NoMask
		float    rmaosAoStr;    // _rmaos occlusion strength (0..4)
		float    reflMult;      // rule reflections multiplier
		float    clearcoat;     // clearcoat strength
		// Row 3 (shared extension slot for Phase B legacy cubemaps & Phase C Skin/FaceGen):
		uint32_t extSlot0;      // Legacy env: cubeSlot | Skin/FaceGen: FaceGenMap0 slot
		uint32_t extSlot1;      // Legacy env: flags (bit0=NEGATE_VIEW, bit1=tintVColor) | Skin/FaceGen: FaceGenMap1 slot
		float    extVal0;       // Legacy env: raw fEnvMapScale | Skin: skin spec/rough helper
		uint32_t extSlot2;      // Skin/FaceGen: _sk.dds subsurface slot | reserved
	};
	static_assert(sizeof(GpuMaterialDesc) == 64, "GpuMaterialDesc must match GpuWorldCommon.glsl (64 bytes)");

	struct GlobalSettings {
		bool  rulesEnabled      = false;
		bool  metalOn           = false;
		bool  debugView         = false;
		bool  rmaosEnabled      = false;
		float rmaosAoStrength   = 0.8f;
		bool  rmaosMetalFromMap = true;
		bool  envLive           = false;
		float envAmount         = 0.5f;
		float envNoMask         = 0.04f;
		bool  noHighlightGlobal = false;
	};

	struct SurfaceInput {
		const MaterialRules::Table*                              table = nullptr;
		const std::unordered_map<std::string, MaterialRules::Rule>* liveOverrides = nullptr;
		const std::unordered_map<std::string, MaterialRules::Rule>* liveMeshOverrides = nullptr;
		std::string                                              normDiffuse;
		MaterialRules::MatchResult                               preMatched = {};
		bool                                                     hasPreMatch = false;
		int                                                      cachedMeshKeywordRule = 0;
		bool                                                     hasCachedMeshRule = false;
		MaterialRules::MeshSignals                               signals = {};
		bool                                                     leanMode = false;
		bool                                                     rmaosReady = false;
		bool                                                     hasCoatTex = false;
		bool                                                     lockedClass = false;
		uint8_t                                                  baseClass = 1u;
		uint8_t                                                  exactOverrideSss = 0u;
	};

	struct ResolvedMaterial {
		uint8_t             matClass          = 1u;
		MetalMode           metalMode         = MetalMode::Off;
		bool                hasRule           = false;
		bool                isExactFileRule   = false;
		bool                isMeshRule        = false;
		bool                hasLiveOverride   = false;
		bool                ruleReflective    = false;
		bool                replaceAuthored   = false;
		bool                noHighlight       = false;
		bool                useEnvMap         = false;
		bool                useCoat           = false;
		int                 ruleIndex         = 0;
		float               metalStrength     = 0.0f;
		float               roughMin          = -1.0f;
		float               roughMax          = -1.0f;
		float               reflMult          = 1.0f;
		float               envScale          = 0.0f;
		float               rmaosAoStrength   = 0.0f;
		bool                rmaosMetalFromMap = false;
		MaterialRules::Rule rule              = {};
	};

	inline uint32_t PackDescFlags(const ResolvedMaterial& m, bool hasRmaos, bool hasCoat) {
		uint32_t f = 0u;
		if (m.hasRule)                            f |= kMatFlagHasRule;
		if (m.useEnvMap)                          f |= kMatFlagUseEnvMap;
		if (hasRmaos && m.rmaosMetalFromMap)      f |= kMatFlagRmaosMetalFromMap;
		if (m.replaceAuthored)                    f |= kMatFlagReplaceAuthored;
		if (m.ruleReflective)                     f |= kMatFlagRuleReflective;
		if (hasCoat)                              f |= kMatFlagHasCoat;
		f |= ((static_cast<uint32_t>(m.metalMode) & 0xFu) << kMatMetalModeShift);
		return f;
	}

	inline GpuMaterialDesc BuildGpuDesc(
		const ResolvedMaterial& m,
		const GlobalSettings& g,
		uint32_t rmaosSlot,
		uint32_t envMaskSlot,
		uint32_t coatSlot,
		float clearcoat = 0.0f)
	{
		const bool hasRmaos = (rmaosSlot != 0u);
		const bool hasCoat = (coatSlot != 0u);
		uint32_t effEnvSlot = envMaskSlot;
		ResolvedMaterial adj = m;
		if (!adj.useEnvMap && adj.metalMode == MetalMode::Mask && effEnvSlot == 0u) {
			adj.metalMode = MetalMode::Guess;
		}
		if (adj.useEnvMap && hasRmaos && adj.rmaosMetalFromMap) {
			adj.useEnvMap = false;
			adj.envScale = 0.0f;
		}
		GpuMaterialDesc d = {};
		d.rmaosSlot     = rmaosSlot;
		d.envMaskSlot   = effEnvSlot;
		d.coatSlot      = coatSlot;
		d.flags         = PackDescFlags(adj, hasRmaos, hasCoat);
		d.roughMin      = adj.roughMin;
		d.roughMax      = adj.roughMax;
		d.metalStrength = adj.metalStrength;
		d.envScale      = adj.envScale;
		d.envNoMask     = g.envNoMask;
		d.rmaosAoStr    = std::clamp(g.rmaosAoStrength, 0.0f, 4.0f);
		d.reflMult      = adj.reflMult;
		d.clearcoat     = clearcoat;
		return d;
	}

	inline uint64_t HashGpuDesc(const GpuMaterialDesc& d) {
		const uint8_t* p = reinterpret_cast<const uint8_t*>(&d);
		uint64_t h = 14695981039346656037ull;
		for (size_t i = 0; i < sizeof(GpuMaterialDesc); i++) {
			h ^= p[i];
			h *= 1099511628211ull;
		}
		return h;
	}

	inline ResolvedMaterial ResolveSurface(const GlobalSettings& g, const SurfaceInput& in, const char** outReason = nullptr) {
		ResolvedMaterial out;
		out.matClass = in.baseClass;
		out.rmaosAoStrength = g.rmaosAoStrength;
		out.rmaosMetalFromMap = g.rmaosMetalFromMap;

		const MaterialRules::Rule* live = nullptr;
		if (in.liveMeshOverrides && !in.liveMeshOverrides->empty() && in.signals.MeshName && in.signals.MeshName[0] && !in.normDiffuse.empty()) {
			const std::string normMesh = MaterialRules::NormalizeMeshName(in.signals.MeshName);
			if (!normMesh.empty()) {
				auto it = in.liveMeshOverrides->find(MaterialRules::MakeMeshKey(normMesh, in.normDiffuse));
				if (it == in.liveMeshOverrides->end())
					it = in.liveMeshOverrides->find(MaterialRules::MakeMeshKey(normMesh, "*"));
				if (it != in.liveMeshOverrides->end()) {
					live = &it->second;
					out.isMeshRule = true;
				}
			}
		}
		if (!live && in.liveOverrides && !in.liveOverrides->empty() && !in.normDiffuse.empty()) {
			auto it = in.liveOverrides->find(in.normDiffuse);
			if (it != in.liveOverrides->end()) live = &it->second;
		}

		MaterialRules::MatchResult baseMatch = in.preMatched;
		int meshRule = 0;
		if (!live && in.table && in.table->MatchMesh(in.normDiffuse, in.signals.MeshName, meshRule)) {
			baseMatch = { meshRule, MaterialRules::MatchKind::MeshExact };
			out.isMeshRule = true;
		} else if (!in.hasPreMatch && in.table && !in.normDiffuse.empty()) {
			baseMatch = in.table->MatchDetailed(in.normDiffuse);
		}
		out.isExactFileRule = (baseMatch.Kind == MaterialRules::MatchKind::Exact);
		out.hasLiveOverride = (live != nullptr);

		int ruleIdx = 0;
		const MaterialRules::Rule* resolvedRule = nullptr;
		if (live) {
			if (live->Name == "default") {
				out.rule = *live;
				resolvedRule = nullptr;
			} else {
				resolvedRule = live;
			}
		} else if (in.table) {
			const int cachedKw = in.hasCachedMeshRule ? in.cachedMeshKeywordRule : -1;
			ruleIdx = in.table->RefineWithMesh(baseMatch, in.signals, outReason, cachedKw, in.leanMode);
			if (ruleIdx > 0) resolvedRule = &in.table->Get(ruleIdx);
		}
		out.ruleIndex = ruleIdx;

		if (resolvedRule) {
			out.rule = *resolvedRule;
			const int sssModel = MaterialRules::SssModelId(resolvedRule->Sss);
			if (!in.lockedClass && sssModel > 0 && sssModel <= 15) {
				out.matClass = static_cast<uint8_t>(sssModel);
			}
			if (g.rulesEnabled) {
				out.hasRule = true;
				if (g.metalOn && resolvedRule->Metal != MaterialRules::MetalOff) {
					out.metalStrength = resolvedRule->Strength;
					out.metalMode = (resolvedRule->Metal == MaterialRules::MetalFull) ? MetalMode::Full
					              : (resolvedRule->Metal == MaterialRules::MetalMask) ? MetalMode::Mask
					                                                                 : MetalMode::Guess;
				} else {
					out.metalMode = MetalMode::Off;
					out.metalStrength = 0.0f;
				}
				if (resolvedRule->RoughMin >= 0.0f) {
					out.roughMin = resolvedRule->RoughMin;
					out.roughMax = resolvedRule->RoughMax;
				}
				out.replaceAuthored = resolvedRule->ReplaceAuthored;
				out.reflMult = resolvedRule->Reflections;
				out.ruleReflective = (resolvedRule->RoughMin >= 0.0f && resolvedRule->RoughMin <= 0.50f && resolvedRule->Reflections >= 0.50f);
			}
		}

		if (!out.hasRule) {
			out.metalMode = (!g.envLive && g.metalOn) ? MetalMode::UnruledGuess : MetalMode::Off;
		}

		const bool envEligible = in.signals.HasEnvMap && !in.signals.IsFaceGen && !in.signals.IsHair &&
		                         !in.signals.IsEyeEnv && !in.signals.IsWindowEnv;
		out.useEnvMap = envEligible && g.envLive && (!in.rmaosReady || !g.rmaosMetalFromMap);
		out.envScale = out.useEnvMap ? std::clamp(in.signals.EnvMapScale, 0.0f, 4.0f) * g.envAmount : 0.0f;
		out.noHighlight = g.noHighlightGlobal && !in.signals.HasSpecular && !out.useEnvMap && !in.rmaosReady && !out.ruleReflective;
		out.useCoat = in.hasCoatTex;
		return out;
	}

} // namespace MaterialResolver
