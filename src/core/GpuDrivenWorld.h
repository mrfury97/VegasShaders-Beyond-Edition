#pragma once

// UNOFFICIAL 2026-12-03 GpuDrivenWorld ([Main.Main.Performance] GpuDrivenWorld, live; default true since 2026-12-04).
// Hybrid Vulkan GPU-driven static world renderer paired with DXVK fork patch 0038 (ID3D9NvrExtBindless):
//   - Extracts static opaque ShadowLightShader meshes into persistent GPU Vertex/Index mega-buffers;
//   - Registers diffuse/normal textures into the DXVK UPDATE_AFTER_BIND bindless descriptor heap;
//   - Runs 2-pass GPU frustum + Hi-Z occlusion culling (Pass 1 prev-frame Occlusion::GpuHizBuf -> Pass 1 draw ->
//     mid-frame reversed-Z Hi-Z build -> Pass 2 visibility recovery -> Pass 2 draw) directly into the 4-MRT
//     GBufferV2 + reversed-Z depth buffer via vkCmdDrawIndexedIndirectCount;
//   - Skips claimed entries in RenderPassImmediatelyHook so Gamebryo's CPU setup & D3D9 draw overhead vanish.

#include <d3d9.h>
#include <unordered_set>
#include "RenderPass.h"
#include "MaterialResolver.h"

class GameSetting;
class NiCamera;

namespace GpuDrivenWorld {
	inline bool Active = false;
	inline bool TwoPass = true;
	inline int  DebugMode = 0;
	inline bool AllowGrassCache = false;

	enum FallbackReason : unsigned {
		FbNotFirstPass = 0, // !pass || !pass[7] || !geometryPtr
		FbGeomType,         // vtable != TriShape/TriStrips or geomData != static TriShapeData/TriStripsData
		FbSkinned,          // g->skinInstance != nullptr
		FbShaderProp,       // !PPLighting or !ShadowLightShader or missing diffuse tex[0]
		FbAlphaBias,        // fAlpha != 1, fFadeAlpha != 1, fDepthBias != 0, alpha blend, unsupported alpha test func
		FbZState,           // missing ZBuffer_Test or ZBuffer_Write
		FbEnvMap,           // Environment / Eye / Window environment mapping flag
		FbParallax,         // Parallax_Shader / Parallax_Occlusion flag
		FbDecal,            // BSSP_DECAL / BSSP_DYNAMIC_DECAL flag
		FbOtherFlags,       // other kSkipFlags0 (MSN, FaceGen, Hair, Landscape, Tree_Billboard, Refraction, etc.) or kSkipFlags1
		FbMultiTex,         // tex[2..5] present (glow map / _rmaos PBR / multi-stage)
		FbSkipMaterial,     // SkipMaterialOf callback
		FbSkeleton,         // HangsOnSkeleton (Bip01 parent)
		FbTexReg,           // RegisterSourceTexture(diffuse) failed
		FbMesh,             // GetOrUploadMesh returned nullptr (budget hit, unsupported layout, or pool full)
		FbCapOrMark,        // sInstances >= kMaxInstances or DeferredRenderer::Marked failed
		FbReasonCount
	};
	inline const char* const FallbackReasonNames[FbReasonCount] = {
		"pass", "geom", "skin", "shader", "alpha", "zstate", "env", "plx",
		"decal", "flags", "tex2-5", "matRule", "bip01", "texReg", "mesh", "cap"
	};

	struct UnclaimedPassStat {
		UInt16   passId = 0;
		UInt32   propVt = 0;
		UInt32   shaderVt = 0;
		unsigned count = 0;
		char     sampleName[40] = {};
	};

	struct LiveStats {
		bool     available = false;
		bool     active = false;
		unsigned claimed = 0;
		unsigned pass1Back = 0;
		unsigned pass1TwoSided = 0;
		unsigned pass2Back = 0;
		unsigned pass2TwoSided = 0;
		unsigned frustumCulled = 0;
		unsigned hizOccluded = 0;
		unsigned cachedMeshes = 0;
		unsigned textureSlots = 0;
		unsigned fallbackPasses = 0;
		unsigned fallbackReasons[FbReasonCount] = {};
		unsigned skinnedClaimed = 0;
		unsigned skinnedParts = 0;
		unsigned skipFl0Bits[32] = {};
		unsigned skipFl1Bits[32] = {};
		unsigned texRegCalls = 0;
		unsigned texCacheHits = 0;
		float    beginMs = 0.0f;
		float    renderMs = 0.0f;
		unsigned shadowClaimed = 0;
		unsigned shadowSkinned = 0;
		unsigned shadowFallback = 0;
		unsigned shadowCascades = 0;
		float    shadowMs = 0.0f;
		unsigned cubeClaimed = 0;
		unsigned cubeSkinned = 0;
		unsigned cubeFallback = 0;
		unsigned cubeFaces = 0;
		float    cubeMs = 0.0f;
		unsigned grassClaimed = 0;
		unsigned grassTufts = 0;
		unsigned grassFallback = 0;
		float    grassMs = 0.0f;
		unsigned leafClaimed = 0;
		unsigned leafFallback = 0;
		float    leafMs = 0.0f;
		unsigned companionFogClaimed = 0;
		unsigned companionEnvClaimed = 0;
		unsigned noLightClaimed = 0;
		unsigned ring0Cells = 0;
		unsigned ring0Refs = 0;
		unsigned ring0WholeRefs = 0;
		unsigned ring0Geoms = 0;
		unsigned ring0Claimed = 0;
		unsigned ring0AccumSkipped = 0;
		unsigned ring0Demoted = 0;
		unsigned ring0ShadowCascades = 0;
		unsigned ring0ShadowSkipped = 0;
		float    ring0Ms = 0.0f;
		unsigned motionDrawn = 0;
		unsigned unclaimedCount = 0;
		UnclaimedPassStat unclaimed[8] = {};
	};
	inline LiveStats Stats = {};

	void OnFrameStart();
	bool BeginRing0Accumulate(NiCamera* camera);
	bool ShouldBypassAccumulateFadeNode(void* fadeNode);
	void BeginFrame(IDirect3DDevice9* dev, void* accumulator, UInt32 first, UInt32 last, SInt32 group, bool world);
	void EndList();
	bool ShouldSkipPass(const void* pass);
	bool ShouldRenderWorld();
	bool IsOuterActive();
	UInt32 ResolveGeometryRefFid(const NiGeometry* geometry);
	bool IsOuterRefCovered(UInt32 refFid);
	void NotifyNearRefDrawn(UInt32 refFid);
	void RegisterGrassIniSetting(GameSetting* setting);
	void RenderWorld(IDirect3DDevice9* dev);
	void RenderObjectMotion(IDirect3DDevice9* dev);
	void RenderBlendedOverlays(IDirect3DDevice9* dev, void* accumulator, UInt32 arg);
	bool HasDeferredPayload();
	void RenderDeferredPayload(IDirect3DDevice9* dev);
	bool HasGrass();
	bool AllGrassClaimed();
	bool WantCacheGrass(const NiGeometry* geometry);
	void NotifyGrassSetup(IDirect3DDevice9* dev, NiGeometry* geometry, const NiSourceTexture* diffuse, IDirect3DTexture9* normalMap, bool isStatic);
	void OnGrassRemovedAll();
	void RenderGrassShadows(IDirect3DDevice9* dev);
	void RenderGrassCards(IDirect3DDevice9* dev);
	void BeginShadowFrame();
	bool IsRing0SunShadowActive();
	bool IsRing0SunShadowBypassed(const void* fadeNode);
	bool IsRing0SunShadowBypassedRef(const void* refr);
	void RenderSunShadowPass(
		IDirect3DDevice9* dev,
		const D3DXMATRIX& lightVP,
		const D3DVIEWPORT9& vp,
		RenderPass* opaquePass,
		RenderPass* alphaPass,
		RenderPass* skinnedPass,
		bool twoSided,
		bool skinnedAlphaTest,
		float landDrop,
		const std::unordered_set<NiGeometry*>& landSet,
		int sunCascadeIdx = -1,
		float sunMinRadius = 0.0f,
		bool includeRing0Static = false,
		bool allowRing0Alpha = true);
	void RenderCubeShadowPass(
		IDirect3DDevice9* dev,
		const D3DXMATRIX& faceVP,
		const D3DXVECTOR3& eyeRel,
		float cubeRange,
		const D3DVIEWPORT9& vp,
		RenderPass* opaquePass,
		RenderPass* alphaPass,
		RenderPass* skinnedPass,
		bool twoSided,
		bool skinnedAlphaTest,
		bool minBlend = false);
	void RenderReflCubePass(
		IDirect3DDevice9* dev,
		const D3DXMATRIX& faceVP,
		const D3DXVECTOR4 psConsts[21],
		const D3DVIEWPORT9& vp,
		RenderPass* opaquePass,
		RenderPass* alphaPass,
		RenderPass* skinnedPass,
		bool twoSided,
		bool skinnedAlphaTest,
		bool leanMode = false);
	void OnFrameEnd();
	void ReleaseResources();
	void ForgetRawTexture(IDirect3DTexture9* tex);
	void ForgetSourceTexture(IDirect3DBaseTexture9* dTex);
	void ResetBindlessForTrim();
	void InvalidateMaterialCache();
	const LiveStats& GetStats();

	struct MaterialInfo {
		bool               skip = false;             // true for unsupported vertex animation / MaterialRules DebugView
		UInt8              skipSub = 0u;             // 1=rmaos 2=cloth 3=tree 4=plant 5=pipboy 6=debug
		UInt8              matClass = 1u;            // 1 = world, 2 = worn gear (Bip01), 11..14 = MaterialSSS model
		bool               hasRule = false;          // true if a MaterialRules entry applies
		UInt8              metalMode = 0u;           // 0=off, 1=guess, 2=mask, 3=full, 4=unruledGuess
		float              metal = 0.0f;             // MaterialRules metal strength (0..1)
		float              roughMin = -1.0f;         // MaterialRules roughMin (< 0 = none)
		float              roughMax = -1.0f;         // MaterialRules roughMax
		bool               envLive = false;          // RmaosDraw::EnvData::Live
		float              envAmount = 0.5f;         // RmaosDraw::EnvData::Amount
		float              envNoMask = 0.0f;         // RmaosDraw::EnvData::NoMask
		IDirect3DTexture9* rmaosTex = nullptr;       // _rmaos sidecar texture (when ready & no coat)
		IDirect3DTexture9* coatTex = nullptr;        // _coat sidecar texture (when present)
		float              rmaosAoStrength = 0.0f;   // _rmaos AO strength
		bool               rmaosMetalFromMap = false;// _rmaos MetalFromMap switch
		bool               replaceAuthored = false;  // MaterialRule authored=replace
		bool               plantWind = false;        // static PlantWind animation in vertex shader
		bool               ruleReflective = false;   // MaterialRule RoughMin<=0.50 & Reflections>=0.50 (bypasses outer diffuse-only skip)
		MaterialResolver::GlobalSettings globals = {};
		MaterialResolver::ResolvedMaterial resolved = {};
	};

	// Optional callbacks populated by Render.cpp for Render-module helpers (ClothWind/PlantPass/MaterialRules/EnvData/SpecFade/ObjectMotion).
	inline bool (*SkipMaterialOf)(NiGeometry* geometry, const NiSourceTexture* diffuse) = nullptr;
	inline void (*QueryMaterialOf)(NiGeometry* geometry, const NiSourceTexture* diffuse, bool hangsOnSkeleton, MaterialInfo& out) = nullptr;
	inline void (*TouchRmaosOf)(const NiSourceTexture* diffuse) = nullptr;
	inline UInt64 (*QueryDynamicStateKeyOf)() = nullptr;
	inline void (*NoteRigidMotionOf)(NiGeometry* geometry) = nullptr;
	inline void (*NoteSkinnedMotionOf)(NiGeometry* geometry, const float* boneMats, UInt32 boneCount) = nullptr;
	inline float (*SpecFadeOf)(const void* geometry) = nullptr;

	struct ListScope {
		bool on = false;
		ListScope(IDirect3DDevice9* dev, void* accumulator, UInt32 first, UInt32 last, SInt32 group, bool world) {
			if (first == 1 && last == 0x25B && group < 0 && world) {
				on = true;
				BeginFrame(dev, accumulator, first, last, group, world);
			}
		}
		~ListScope() { if (on) EndList(); }
	};
}
