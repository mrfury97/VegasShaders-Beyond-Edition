#pragma once

// Pure eligibility helpers for GpuDrivenWorld world & SpeedTree claiming.
// Shared between src/core/GpuDrivenWorld.cpp and tests/audit_stability_tests.cpp.

#include <cstdint>

namespace GpuWorldEligibility {

	constexpr uint32_t kVtblPPLighting              = 0x010AE0D0u;
	constexpr uint32_t kVtblShadowLight             = 0x010AF2F8u;
	constexpr uint32_t kVtblLighting30Prop          = 0x010B9910u;
	constexpr uint32_t kVtblLighting30Shader        = 0x010BA0F8u;
	constexpr uint32_t kVtblParallaxShader          = 0x010BB7A8u;
	constexpr uint32_t kVtblSpeedTreeBranchProp     = 0x010B9338u;
	constexpr uint32_t kVtblSpeedTreeBranchShader   = 0x010BC070u;
	constexpr uint32_t kVtblSpeedTreeLeafProp       = 0x010B9700u;
	constexpr uint32_t kVtblSpeedTreeLeafShader     = 0x010B9190u;
	constexpr uint32_t kVtblNoLightingProp          = 0x010AE670u;
	constexpr uint32_t kVtblNoLightingShader        = 0x010BB230u;
	constexpr uint32_t kVtblSkinShader              = 0x010BB980u;

	constexpr uint16_t kPassLeavesAd                = 0x03Eu; // BSSM_LEAVES_AD
	constexpr uint16_t kPassLeavesAdPt              = 0x03Fu; // BSSM_LEAVES_ADPt

	inline bool IsClaimableWorldPassId(uint16_t id) {
		if (id == 0xFCu || id == 0xFDu) return true;
		if (id >= 0xC3u && id <= 0xFAu) return true;
		if ((id >= 0x95u && id <= 0xC2u) || id == 0xFBu || (id >= 0xFEu && id <= 0x12Bu)) return true;
		if (id >= 0x17Fu && id <= 0x1BAu) return true;
		return false;
	}

	inline bool IsClaimableWorldShader(uint32_t propVt, uint32_t shaderVt, bool objDisplaceLive, bool isSkinned, bool skinAllowed = false) {
		if (propVt == kVtblPPLighting && shaderVt == kVtblShadowLight) return true;
		if (propVt == kVtblLighting30Prop && shaderVt == kVtblLighting30Shader) return true;
		if (propVt == kVtblPPLighting && shaderVt == kVtblParallaxShader && !objDisplaceLive && !isSkinned) return true;
		if (propVt == kVtblSpeedTreeBranchProp && shaderVt == kVtblSpeedTreeBranchShader && !isSkinned) return true;
		if (skinAllowed && propVt == kVtblPPLighting && shaderVt == kVtblSkinShader) return true;
		return false;
	}

	inline bool IsSkinCompanionPass(uint16_t id, bool skipSpecular) noexcept {
		if (id == 0x254u) return true;                        // BSSM_FOG_S
		if (id >= 0x14Au && id <= 0x153u) return true;        // BSSM_TEXTURE_SFg*
		if (id >= 0x132u && id <= 0x149u) return true;        // DIFFUSE*
		if (skipSpecular && id >= 0x154u && id <= 0x177u) return true; // BSSM_SPECULARDIR..2x_SPECULARPT3_Sb
		return false;
	}

	inline bool IsClaimableShadowProp(uint32_t shadeVt) {
		return shadeVt == kVtblPPLighting || shadeVt == kVtblLighting30Prop || shadeVt == kVtblSpeedTreeBranchProp;
	}

	// SpeedTreeBranchShaderProperty is constructed in code by BSTreeModel rather than loaded from a NIF,
	// so it omits NIF-serialized BSSP_ZBUFFER_TEST / BSSP_ZBUFFER_WRITE bits even though SpeedTreeBranchShader
	// always enables Z-test and Z-write.
	inline bool RequiresNifZStateFlags(uint32_t propVt) noexcept {
		return propVt != kVtblSpeedTreeBranchProp;
	}

	// Non-terrain GDW shaders read _rmaos and envMask exclusively from GpuMaterialDesc,
	// so inst.tex[3] is free to hold parallaxSlot alongside hasRmaos/useEnvMap.
	// If a mesh carries the parallax flag without a height texture, draw it without
	// GW_FLAG_PARALLAX rather than leaking it back to D3D9.
	inline bool ResolveParallaxState(bool wantParallax, bool isSkinned, bool isStaticDecal, bool hasHeightTex, bool& outIsParallax) {
		outIsParallax = false;
		if (!wantParallax) return true;
		if (isSkinned || isStaticDecal) return false;
		outIsParallax = hasHeightTex;
		return true;
	}

	inline bool IsClaimableLeafPass(uint16_t passId, bool lampsLive, bool hasPointLight) {
		if (passId == kPassLeavesAd) return true;
		if (passId == kPassLeavesAdPt) return !(lampsLive && hasPointLight);
		return false;
	}

	inline bool IsCompanionFogPass(uint16_t id) noexcept {
		return id == 0x252u || id == 0x254u; // BSSM_FOG, BSSM_FOG_S
	}

	inline bool IsCompanionEnvPass(uint16_t id) noexcept {
		return id >= 0x244u && id <= 0x24Bu; // BSSM_2x_ENVMAP*
	}

	// Non-skinned, non-falloff opaque BSShaderNoLighting passes:
	// BSSM_NOLIGHTING (0x42), _VC (0x43), _MAT (0x44), _MAT_VC (0x45).
	inline bool IsClaimableNoLightPassId(uint16_t id) noexcept {
		return id >= 0x42u && id <= 0x45u;
	}

	// BSSM_LANDLO_A (TerrainFadeTemplate.hlsl): 100% clipped when OuterRingLod active.
	inline bool IsLandFadePassId(uint16_t id) noexcept {
		return id == 0x230u;
	}

	inline bool IsClaimableNoLightShader(uint32_t propVt, uint32_t shaderVt, bool isSkinned) noexcept {
		return !isSkinned && propVt == kVtblNoLightingProp && shaderVt == kVtblNoLightingShader;
	}

	inline bool IsParallaxCompanionPass(uint16_t id) noexcept {
		return (id >= 0x132u && id <= 0x149u) || (id >= 0x154u && id <= 0x177u);
	}

	inline bool IsClaimableBlendNoLightPassId(uint16_t id) noexcept {
		return (id >= 0x42u && id <= 0x45u) || (id >= 0x4Au && id <= 0x4Du);
	}

	// Returns 0=alpha, 1=addPremul (SRC_ALPHA/ONE), 2=addStraight (ONE/ONE), 3=multiply, or -1 if unsupported.
	inline int ClassifyBlendMode(uint16_t srcBlend, uint16_t dstBlend) noexcept {
		if (srcBlend == 6u && dstBlend == 7u) return 0; // SRC_ALPHA, INV_SRC_ALPHA
		if (srcBlend == 6u && dstBlend == 1u) return 1; // SRC_ALPHA, ONE (premultiply rgb*=a for ONE/ONE pipe)
		if (srcBlend == 1u && dstBlend == 1u) return 2; // ONE, ONE
		if ((srcBlend == 2u && dstBlend == 0u) || (srcBlend == 0u && dstBlend == 3u)) return 3; // DST_COLOR/ZERO or ZERO/SRC_COLOR
		return -1;
	}

	inline bool IsCaseInsensitivePrefix(const char* s, const char* prefix) noexcept {
		if (!s || !prefix) return false;
		for (size_t i = 0; prefix[i] != '\0'; ++i) {
			unsigned char a = static_cast<unsigned char>(s[i]);
			if (a == 0u) return false;
			if (a >= 'A' && a <= 'Z') a = static_cast<unsigned char>(a + ('a' - 'A'));
			unsigned char b = static_cast<unsigned char>(prefix[i]);
			if (b >= 'A' && b <= 'Z') b = static_cast<unsigned char>(b + ('a' - 'A'));
			if (a != b) return false;
		}
		return true;
	}

	// Optional distant interior mouth & sub-pixel eye cull predicate for RenderPassImmediatelyHook (World context only;
	// caller disables during menus, dialogue, VATS, and scoped aiming; must run BEFORE BeginPass/DisableNonVolatileConstants).
	inline bool IsDistantFacialSubPartCullable(const char* geomName, float distSq, bool allowCull) noexcept {
		if (!allowCull || !geomName) return false;
		if (!IsCaseInsensitivePrefix(geomName, "facegen")) return false;
		const char* tail = geomName + 7;
		if (IsCaseInsensitivePrefix(tail, "teeth") ||
			IsCaseInsensitivePrefix(tail, "tongue") ||
			IsCaseInsensitivePrefix(tail, "mouth")) {
			return distSq > (450.0f * 450.0f);
		}
		if (IsCaseInsensitivePrefix(tail, "eye")) {
			return distSq > (1500.0f * 1500.0f);
		}
		return false;
	}

	// Reject CPU-morphed geometry (FaceGen lip-sync/blinking/expressions, VOLATILE buffers, FaceGen* sub-meshes,
	// BSFaceGenNiNode children, and animated-controller FaceGen meshes) so static sMeshCache never freezes animated
	// vertices on D3D9-owned facial meshes.
	// Phase 6: bone-skinned SkinShader body/arm/hand meshes (e.g. Arms:0, LeftHand01) carry BSShaderProperty::FaceGen
	// (0x400) solely for fg0/fg1 skin-tone tint maps (static VBs, not under BSFaceGenNiNode, not FaceGen*, no morph
	// controller, and GetOrUploadMesh still rejects D3DUSAGE_DYNAMIC VBs).
	// NVActorPerf Phase 4 bridge: allow static-VB FaceGenAccessory (rigid glasses/earrings) and NVActorPerf-frozen
	// distant FaceGenFace (automatic 0-frame fallback to D3D9 the instant NVActorPerf unfreezes the head).
	inline bool IsCpuMorphedGeometry(
		uint32_t shadeFl0,
		uint16_t dirtyFlags,
		const char* geomName,
		bool allowFaceGenSkinTint = false,
		bool underFaceGenNode = false,
		bool hasController = false,
		bool allowFrozenFaceGen = false,
		bool allowStaticFaceGenAccessory = false) noexcept {
		if ((dirtyFlags & 0x7000u) == 0x2000u) return true;        // NiGeometryData::VOLATILE consistency
		const bool isFaceGenPrefix = IsCaseInsensitivePrefix(geomName, "facegen");
		if (allowStaticFaceGenAccessory && isFaceGenPrefix && !hasController &&
			(shadeFl0 & 0x00000400u) == 0u && IsCaseInsensitivePrefix(geomName + 7, "accessory")) {
			return false;
		}
		if (allowFrozenFaceGen && isFaceGenPrefix && !hasController &&
			IsCaseInsensitivePrefix(geomName + 7, "face")) {
			return false;
		}
		if (underFaceGenNode) return true;
		if (isFaceGenPrefix) return true;
		if ((shadeFl0 & 0x00000400u) != 0u) {                      // BSShaderProperty::FaceGen
			if (!allowFaceGenSkinTint || hasController) return true;
		}
		return false;
	}

} // namespace GpuWorldEligibility
