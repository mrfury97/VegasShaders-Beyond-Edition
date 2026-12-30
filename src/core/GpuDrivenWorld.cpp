// UNOFFICIAL 2026-12-03 GpuDrivenWorld ([Main.Main.Performance] GpuDrivenWorld, live; default true since 2026-12-04).
// Hybrid Vulkan GPU-driven static world renderer paired with DXVK fork patch 0038 (ID3D9NvrExtBindless).

#include "GpuDrivenWorld.h"
#include <xmmintrin.h>
#include "HookTimer.h"
#include "GpuWorldEligibility.h"
#include "Ring0Classifier.h"
#include "Ring0World.h"
#include "DeferredFoliage.h"
#include "FoldFog.h"
#include "MaterialRules.h"
#include "DxvkCompute.h"
#include "GpuProfiler.h"
#include "DeferredRenderer.h"
#include "CapturedNormals.h"
#include "VmCoat.h"
#include "LinearScene.h"
#include "Occlusion.h"
#include "DeferredFog.h"
#include "DeferredWetness.h"
#include "PassSort.h"
#include "OnePassDepth.h"
#include "HiddenObjectCulling.h"
#include "ClothWind.h"
#include "PlantWind.h"
#include "RenderRect.h"
#include "SkinBones.h"
#include "SkinBodyMatch.h"
#include "NewGrass.h"
#include "GrassShadows.h"
#include "GrassWind.h"
#include "GrassCardLod.h"
#include "AlphaCoverageMips.h"
#include "DdsTranscode.h"
#include "../effects/Grass/Grass.h"
#include "../effects/PBR/PBR.h"
#include "../effects/Sandstorm/Sandstorm.h"
#include "../effects/ShadowsExteriors/ShadowsExterior.h"
#include "../effects/POM/POM.h"
#include "../effects/Terrain/Terrain.h"
#include "../effects/Water/Water.h"
#include "AlphaHash.h"
#include "../effects/TAA/TAA.h"
#include "OuterRingLod.h"	// UNOFFICIAL 2026-12-06 (1.10-assetbank): static outer-ring LOD streaming manager
#include "TextureOffload.h"	// UNOFFICIAL 2026-12-06 (1.10-assetbank): opt-in 4K static world texture proxy offload
#include "../effects/Flashlight/Flashlight.h"
#include "FlashlightDeferred.h"
#include "ObjectMotion.h"
#include "RtCore.h"
#include "GrassSpanAllocator.h"
#include "EyeMesh.h"
#include "DeferredSkin.h"
#include "../effects/Skin/Skin.h"
#include "BlendedLayerFix.h"

namespace RtPathTrace { bool Replacing(); }

#include <unordered_map>
#include <vector>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <float.h>
#include <intrin.h>

namespace GpuDrivenWorld {
namespace {

	// Engine vtable & default-texture constants (FNV 1.4.0.525, matching MergeCopies.cpp)
	constexpr UInt32 kVtblTriShape        = 0x0109D454u;
	constexpr UInt32 kVtblTriStrips       = 0x0109CD44u;
	constexpr UInt32 kVtblTriShapeData    = 0x0109DAC4u;
	constexpr UInt32 kVtblTriStripsData   = 0x0109D8ACu;
	constexpr UInt32 kVtblPPLighting          = GpuWorldEligibility::kVtblPPLighting;
	constexpr UInt32 kVtblShadowLight         = GpuWorldEligibility::kVtblShadowLight;
	constexpr UInt32 kVtblLighting30Prop      = GpuWorldEligibility::kVtblLighting30Prop;
	constexpr UInt32 kVtblLighting30Shader    = GpuWorldEligibility::kVtblLighting30Shader;
	constexpr UInt32 kVtblParallaxShader      = GpuWorldEligibility::kVtblParallaxShader;
	constexpr UInt32 kVtblSpeedTreeBranchProp = GpuWorldEligibility::kVtblSpeedTreeBranchProp;
	constexpr UInt32 kVtblSpeedTreeBranchShader = GpuWorldEligibility::kVtblSpeedTreeBranchShader;
	constexpr UInt32 kVtblSpeedTreeLeafProp   = GpuWorldEligibility::kVtblSpeedTreeLeafProp;
	constexpr UInt32 kVtblSpeedTreeLeafShader = GpuWorldEligibility::kVtblSpeedTreeLeafShader;
	constexpr UInt32 kDefaultNormalMap    = 0x011F9510u;
	constexpr UInt32 kDefaultNormalGloss  = 0x011F9518u;

	constexpr UInt32 kMaxVertices         = 6710886u; // ~256 MiB packed 40 B vertex mega-buffer
	constexpr UInt32 kMaxIndices          = 16777216u; // 64 MiB index mega-buffer
	constexpr UInt32 kMaxInstances        = 65536u;
	constexpr UInt32 kMaxOuterInstances   = 131072u;   // 18 MiB persistent outer instance buffer
	constexpr UInt32 kMaxOuterMaterials   = 12288u;    // 0 = default, 1..12287 = persistent outer + Ring-0 materials
	constexpr UInt32 kMaxTotalMaterials   = 20480u;    // 12288..20479 = per-frame inner materials
	constexpr UInt32 kMaxBones            = 16384u;   // 768 KiB bone matrix buffer (3x4 camera-relative per bone)
	constexpr UInt32 kMaxShadowInstances  = 98304u;   // 6 MiB shadow instance buffer across cube faces + sun cascades + outer ring per frame
	constexpr UInt32 kMaxShadowBones      = 65536u;   // 3 MiB shadow bone matrix buffer across cube faces + sun cascades per frame
	constexpr UInt32 kMaxGrassBatches     = 6144u;
	constexpr UInt32 kMaxGrassChunks      = 65535u;   // GDW-10: flat 1D 64-tuft chunk dispatch table (512 KiB)
	constexpr UInt32 kMaxGrassTufts       = 3145728u; // 48 MiB persistent tuft SSBO
	constexpr UInt32 kMaxGrassVisPerBucket = 524288u; // 1.04M total visible tufts/frame across both buckets (64 MiB VRAM, 0 B 32-bit VA)
	constexpr UInt32 kGrassRingCount      = 4u;       // 0=near LOD0, 1=mid LOD0, 2=LOD1, 3=LOD2
	constexpr UInt32 kGrassStatsBytes     = 48u;      // 12 uint32 counters (vis/fade/frustum/hiz/thin/lod0..2)
	constexpr UInt32 kMaxLeafVerts        = 262144u;  // 12 MiB leaf vertex pool (0 B 32-bit VA)
	constexpr UInt32 kMaxLeafIndices      = 524288u;  // 2 MiB leaf index pool
	constexpr UInt32 kMaxLeafDataVec4     = 8192u;    // 128 KiB deduplicated leafBase[48] tables (~170 species)
	constexpr UInt32 kMaxLeafInstances    = 4096u;    // 512 KiB per-frame leaf instances
	constexpr UInt32 kMeshBudgetCount     = 32u;
	constexpr UInt32 kMeshBudgetBytes     = 2u * 1024u * 1024u;
	constexpr UINT   kUploadChunkBytes    = 65536u;
	constexpr UINT   kStatsBytes          = 64u;
	constexpr UINT   kHizLevels           = 6u;

	// GpuWorldCommon.glsl flags (must stay in sync with shaders)
	constexpr UInt32 kFlagTwoSided        = 0x0001u;
	constexpr UInt32 kFlagAlphaTest       = 0x0002u;
	constexpr UInt32 kFlagSpecular        = 0x0004u;
	constexpr UInt32 kFlagHasSun          = 0x0008u;
	constexpr UInt32 kFlagClampU          = 0x0010u;
	constexpr UInt32 kFlagClampV          = 0x0020u;
	constexpr UInt32 kFlagHasTangent      = 0x0040u;
	constexpr UInt32 kFlagNoHighlight     = 0x0080u;
	constexpr UInt32 kFlagHasVColor       = 0x1000u;
	constexpr UInt32 kFlagIsExterior      = 0x2000u;
	constexpr UInt32 kFlagEnvMapped       = 0x4000u;
	constexpr UInt32 kFlagHasGlow         = 0x8000u;
	constexpr UInt32 kFlagSkinned         = 0x00010000u;
	constexpr UInt32 kFlagCastsShadow     = 0x00100000u;
	constexpr UInt32 kFlagDecal           = 0x10000000u;
	constexpr UInt32 kFlagParallax        = 0x20000000u;
	constexpr UInt32 kFlagPlantWind       = 0x40000000u;
	constexpr UInt32 kFlagModelSpaceNorm  = 0x80000000u;

	__forceinline bool IsFiniteFast(float f) {
		UInt32 u;
		std::memcpy(&u, &f, sizeof(u));
		return (u & 0x7F800000u) != 0x7F800000u;
	}

	inline UInt32 PackOctSnorm2x16(float nx, float ny, float nz) {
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
		const int16_t qx = (int16_t)std::clamp(_mm_cvtss_si32(_mm_set_ss(std::clamp(ox, -1.0f, 1.0f) * 32767.0f)), -32767, 32767);
		const int16_t qy = (int16_t)std::clamp(_mm_cvtss_si32(_mm_set_ss(std::clamp(oy, -1.0f, 1.0f) * 32767.0f)), -32767, 32767);
		return (UInt32)(uint16_t)qx | ((UInt32)(uint16_t)qy << 16u);
	}

	inline UInt32 PackSnorm4x8(float tx, float ty, float tz, float hasTan) {
		int8_t q[4] = {};
		if (hasTan > 0.5f) {
			const float len = sqrtf(tx * tx + ty * ty + tz * tz);
			if (!(len > 1.0e-6f)) { tx = 1.0f; ty = 0.0f; tz = 0.0f; }
			else { tx /= len; ty /= len; tz /= len; }
			q[0] = (int8_t)std::clamp(_mm_cvtss_si32(_mm_set_ss(std::clamp(tx, -1.0f, 1.0f) * 127.0f)), -127, 127);
			q[1] = (int8_t)std::clamp(_mm_cvtss_si32(_mm_set_ss(std::clamp(ty, -1.0f, 1.0f) * 127.0f)), -127, 127);
			q[2] = (int8_t)std::clamp(_mm_cvtss_si32(_mm_set_ss(std::clamp(tz, -1.0f, 1.0f) * 127.0f)), -127, 127);
			q[3] = 127;
		}
		return (UInt32)(uint8_t)q[0]
		     | ((UInt32)(uint8_t)q[1] << 8u)
		     | ((UInt32)(uint8_t)q[2] << 16u)
		     | ((UInt32)(uint8_t)q[3] << 24u);
	}

	struct alignas(4) GpuWorldVertex {
		float  px, py, pz;
		float  u, v;
		UInt32 normOct;
		UInt32 tanSnorm;
		UInt32 color;
		UInt32 boneIdx;
		UInt32 boneWt;
	};
	static_assert(sizeof(GpuWorldVertex) == 40, "GpuWorldVertex must match GpuWorldCommon.glsl (40 bytes)");

	struct alignas(16) GpuWorldInstance {
		float  row0[4];
		float  row1[4];
		float  row2[4];
		float  bmin[4];
		float  bmax[4];
		UInt32 geom[4];
		UInt32 tex[4];
		float  matParams[4];
		float  matParams2[4];
	};
	static_assert(sizeof(GpuWorldInstance) == 144, "GpuWorldInstance must match GpuWorldCommon.glsl (144 bytes)");

	struct DrawIndexedIndirectCmd {
		UInt32 indexCount;
		UInt32 instanceCount;
		UInt32 firstIndex;
		SInt32 vertexOffset;
		UInt32 firstInstance;
	};
	static_assert(sizeof(DrawIndexedIndirectCmd) == 20, "DrawIndexedIndirectCmd must be 20 bytes");

	struct alignas(16) GpuShadowInstance {
		float  row0[4];
		float  row1[4];
		float  row2[4];
		UInt32 info[4]; // x = flags | ((boneBase & 0x7FFFu) << 17u), y = diffuseTexSlot
	};
	static_assert(sizeof(GpuShadowInstance) == 64, "GpuShadowInstance must match GpuShadow.vert (64 bytes)");

	struct alignas(16) ShadowPushData {
		float  vpRows[4][4];
		UInt32 meta[4];
	};
	static_assert(sizeof(ShadowPushData) == 80, "ShadowPushData must match GpuShadow.vert (80 bytes)");

	struct alignas(16) CubeShadowPushData {
		float  vpRows[4][4];
		float  lightPosRange[4];
		UInt32 meta[4];
	};
	static_assert(sizeof(CubeShadowPushData) == 96, "CubeShadowPushData must match GpuCubeShadow.vert (96 bytes)");

	struct alignas(16) Ring0ShadowCullFrame {
		float  frustumPlanes[5][4];
		float  anchorDelta[4];
		UInt32 params[4];
	};
	static_assert(sizeof(Ring0ShadowCullFrame) == 112, "Ring0ShadowCullFrame must match GpuShadowRing0Cull.comp (112 bytes)");

	struct alignas(16) ShadowRing0Push {
		float  vpRows[4][4];
		float  anchorDelta[4];
		UInt32 meta[4];
	};
	static_assert(sizeof(ShadowRing0Push) == 96, "ShadowRing0Push must match GpuShadowRing0.vert (96 bytes)");

	// Phase 7: Pure-Vulkan GDW ObjectMotion entry + push constants (must match GpuWorldMotion.vert / .frag).
	constexpr UInt32 kMaxMotionInstances = 4096u;
	struct alignas(16) GpuMotionEntry {
		float  prevRow0[4];
		float  prevRow1[4];
		float  prevRow2[4];
		UInt32 meta[4]; // x = worldInstIdx, y = prevBoneBase (skinned), z = flags, w = 0
	};
	static_assert(sizeof(GpuMotionEntry) == 64, "GpuMotionEntry must match GpuWorldMotion.vert (64 bytes)");

	struct alignas(16) MotionPushData {
		float  camDeltaMaxSq[4]; // xyz = curCam - prevCam, w = maxMoveSq
		UInt32 meta[4];          // x = motionCount, y = worldInstCount, z = maxVerts, w = 0
	};
	static_assert(sizeof(MotionPushData) == 32, "MotionPushData must match GpuWorldMotion.vert/.frag (32 bytes)");

	struct alignas(16) GpuWorldFrame {
		float  vpRows[4][4];
		float  frustumPlanes[6][4];
		float  hizOrigin[4];
		float  hizSide[4];
		float  hizUp[4];
		float  hizFwd[4];
		float  hizDim[4];
		UInt32 prevHizLvl[6][4];
		UInt32 curHizLvl[6][4];
		float  ambientColor[4];
		float  fogColor[4];
		float  fogParams[4];
		float  skySH[9][4];
		float  sunDir[4];
		float  misc[4];
		float  misc2[4];
		float  viewport[4];
		float  pbrEnv[4];
		float  alphaHash[4];
		float  texParams[4];
		float  terrainSkySH[9][4];
		float  terrainData[4];
		float  terrainAmbient[4];
		float  terrainMacro[4];
		float  camWorldPos[4];
		float  outerObjClip[4];
		float  outerTerClip[4];
		float  outerGrassFade[4];
		float  vanillaBridge[4];
		float  dustData[4];
		float  dustColor[4];
		float  dustOrigin[4];
		float  microShadow[4];
		float  terrainVarData[4];
		float  terrainVarExtra[4];
		float  parallaxData[4];
		float  outerDelta[4];
		float  pbrMetal[4];
		float  legacyEnvParams[4];
		float  skinMaterial[4];
		float  skinLook[4];
		float  skinColor[4];
	};
	static_assert(sizeof(GpuWorldFrame) == 1216, "GpuWorldFrame must match GpuWorldCommon.glsl (1216 bytes)");

	struct alignas(16) GpuGrassFrame {
		float  vpRows[4][4];
		float  frustumPlanes[6][4];
		float  camPos[4];
		float  windData[4];
		float  windLanes[4];
		float  grassPairing[4];
		float  alphaParam[4];
		float  bendData[4];
		float  translucency[4];
		float  sunDir[4];
		float  sunColor[4];
		float  ambientColor[4];
		float  fogColor[4];
		float  fogParams[4];
		float  brightness[4];
		float  pbrMisc[4];
		float  materialParams[4];
		float  extraParams[4];
		float  skySH[9][4];
		float  lightData[4];
		float  lampPos[8][4];
		float  lampColor[8][4];
		float  hizOrigin[4];
		float  hizSide[4];
		float  hizUp[4];
		float  hizFwd[4];
		float  hizDim[4];
		UInt32 curHizLvl[6][4];
		UInt32 limits[4];
		float  alphaHash[4];
		float  linSunBase[4];
		float  fdHue[4];
		float  linAmbBase[4];
		float  thinLodParams[4];
		float  thinRingParams[4];
	};
	static_assert(sizeof(GpuGrassFrame) == 1120, "GpuGrassFrame must match GpuGrassCardCommon.glsl (1120 bytes)");

	struct alignas(16) GpuGrassBatch {
		float  scaleMask[4];
		float  lodBatch[4];
		UInt32 geom[4];
		UInt32 texAndTufts[4];
	};
	static_assert(sizeof(GpuGrassBatch) == 64, "GpuGrassBatch must match GpuGrassCardCommon.glsl (64 bytes)");

	struct alignas(16) GpuGrassVisibleTuft {
		UInt32 data[4];
	};
	static_assert(sizeof(GpuGrassVisibleTuft) == 16, "GpuGrassVisibleTuft must match GpuGrassCardCommon.glsl (16 bytes)");

	struct alignas(16) GrassCullPushData {
		float  shadowVpRows[4][4];
		float  shadowParams[4];
		UInt32 meta[4];
	};
	static_assert(sizeof(GrassCullPushData) == 96, "GrassCullPushData must match GpuGrassCardCull.comp (96 bytes)");

	struct alignas(16) GrassShadowPushData {
		float  vpRows[4][4];
		UInt32 meta[4];
	};
	static_assert(sizeof(GrassShadowPushData) == 80, "GrassShadowPushData must match GpuGrassCardShadow.vert (80 bytes)");

	// SpeedTree leaf GPU-driven structs (must match GpuLeaf.vert / GpuLeaf.frag byte-for-byte)
	struct alignas(4) GpuLeafVertex {
		float px, py, pz;
		float u, v;
		float nx, ny, nz;
		float bx, by, bz, bw;
	};
	static_assert(sizeof(GpuLeafVertex) == 48, "GpuLeafVertex must match GpuLeaf.vert (48 bytes)");

	struct alignas(16) GpuLeafFrame {
		float vpRows[4][4];
		float camWorldPos[4];
		float viewport[4];
		float ambientColor[4];
		float diffuseColor[4];
		float fogColor[4];
		float fogParams[4];
		float sunDirWorld[4];
		float translucency[4];
		float alphaHash[4];
		float leafStorm[4];
		float plantWind[3][4];
		float rockParams[4];
		float rustleParams[4];
		float windMatrixes[16][4];
		float skySH[9][4];
		float misc[4];
	};
	static_assert(sizeof(GpuLeafFrame) == 720, "GpuLeafFrame must match GpuLeaf.vert (720 bytes)");

	struct alignas(16) GpuLeafInstance {
		float  row0[4];
		float  row1[4];
		float  row2[4];
		float  camRightModel[4];
		float  camUpModel[4];
		float  sunDirModel[4];
		UInt32 geom[4];
		UInt32 tex[4];
	};
	static_assert(sizeof(GpuLeafInstance) == 128, "GpuLeafInstance must match GpuLeaf.vert (128 bytes)");

	struct MeshKey {
		const NiGeometryBufferData* data;
		const IDirect3DVertexBuffer9* vb0;
		const IDirect3DIndexBuffer9* ib;
		UInt32 vertCount;
		UInt32 triCount;
		UInt32 baseVertexIndex;
		UInt8  isSkinned;
		UInt64 extraHash = 0ull;

		bool operator==(const MeshKey& o) const {
			return data == o.data && vb0 == o.vb0 && ib == o.ib &&
				vertCount == o.vertCount && triCount == o.triCount &&
				baseVertexIndex == o.baseVertexIndex && isSkinned == o.isSkinned &&
				extraHash == o.extraHash;
		}
	};
	struct MeshKeyHash {
		size_t operator()(const MeshKey& k) const {
			UInt64 h = 14695981039346656037ull;
			auto mix = [&](UInt64 v) { h = (h ^ v) * 1099511628211ull; };
			mix((uintptr_t)k.data);
			mix((uintptr_t)k.vb0);
			mix((uintptr_t)k.ib);
			mix(k.vertCount);
			mix(k.triCount);
			mix(k.baseVertexIndex);
			mix(k.isSkinned);
			mix(k.extraHash);
			return (size_t)h;
		}
	};

	struct CachedMesh {
		UInt32 firstIndex = 0;
		UInt32 indexCount = 0;
		UInt32 allocIndexCount = 0; // total index span (LOD0 + optional LOD1/LOD2 for grass templates)
		UInt32 vertexOffset = 0;
		UInt32 vertCount = 0;
		UInt32 lod1FirstIndex = 0;
		UInt32 lod1IndexCount = 0;
		UInt32 lod1VertexOffset = 0;
		UInt32 lod2FirstIndex = 0;
		UInt32 lod2IndexCount = 0;
		UInt32 lod2VertexOffset = 0;
		mutable UInt32 lastUsedFrame = 0;
		mutable UInt32 lastMainFrame = 0;
		float  bmin[3] = {};
		float  bmax[3] = {};
		bool   hasTangent = false;
		bool   pinned = false;
	};

	struct SpanAllocator {
		struct Span { UInt32 off; UInt32 cnt; };
		std::vector<Span> freeSpans;
		UInt32 cap = 0u;
		UInt32 used = 0u;

		void Reset(UInt32 c) {
			cap = c;
			used = 0u;
			freeSpans.clear();
			if (c > 0u) freeSpans.push_back({ 0u, c });
		}

		bool Alloc(UInt32 n, UInt32& outOff) {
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

		void Free(UInt32 off, UInt32 n) {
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

	struct RetiredMeshSpan {
		UInt32 vOff = 0u;
		UInt32 vCnt = 0u;
		UInt32 iOff = 0u;
		UInt32 iCnt = 0u;
		UInt32 readyFrame = 0u;
	};

	struct VertElem {
		int    stream = -1;
		UINT   offset = 0;
		BYTE   type   = D3DDECLTYPE_UNUSED;
	};

	struct VertLayout {
		VertElem pos;
		VertElem norm;
		VertElem tan;
		VertElem uv;
		VertElem uv1;
		VertElem col;
		VertElem blendIdx;
		VertElem blendWt;
	};

	template<typename T>
	struct ComPtr {
		T* ptr = nullptr;
		~ComPtr() { if (ptr) ptr->Release(); }
		ComPtr() = default;
		ComPtr(const ComPtr&) = delete;
		ComPtr& operator=(const ComPtr&) = delete;
	};

	// Cached settings
	UInt32 sSettingsRev          = 0xFFFFFFFFu;
	bool   sWanted               = false;
	bool   sRing0Wanted          = true;
	bool   sRing0BypassWanted    = true;
	bool   sPrevWantedInit       = false;
	bool   sTwoPass              = true;
	int    sDebugMode            = 0;
	bool   sGpuGrassWanted       = false;
	bool   sTerrainMacroOn       = true;
	bool   sTerrainVarOn         = false;
	bool   sVanillaBridgeOn      = true;
	float  sVanillaBridgeDielMax = 1.0f;
	bool   sOuterTickedThisFrame = false;

	void RefreshSettings();

	// Extension & GPU resource state
	ID3D9NvrExtBindless*         sBindless         = nullptr;
	ID3D9NvrExtBindless2*        sBindless2        = nullptr;
	bool                         sBindlessCubeReady = false;
	std::unordered_map<IDirect3DBaseTexture9*, UINT> sCubeTexSlots;
	UInt32                       sCubeSlotCount    = 0u;
	ID3D9NvrExtAsset*            sAssetExt         = nullptr;
	ID3D9NvrExtAsset2*           sAsset2           = nullptr;
	ID3D9NvrExtReadback*         sReadback         = nullptr;
	ID3D9NvrExtBindlessPipeline* sDrawPipe            = nullptr;
	ID3D9NvrExtBindlessPipeline* sDrawOpaquePipe      = nullptr;
	ID3D9NvrExtBindlessPipeline* sOuterDrawPipe       = nullptr;
	ID3D9NvrExtBindlessPipeline* sOuterDrawOpaquePipe = nullptr;
	ID3D9NvrExtBindlessPipeline* sCoatPipe            = nullptr;
	ID3D9NvrExtBindlessPipeline* sPayloadPipe         = nullptr;
	ID3D9NvrExtBindlessPipeline* sOuterPayloadPipe    = nullptr;
	ID3D9NvrExtBindlessPipeline* sCoatPayloadPipe     = nullptr;
	ID3D9NvrExtBindlessPipeline* sShadowOpaquePipe    = nullptr;
	ID3D9NvrExtBindlessPipeline* sShadowAlphaPipe     = nullptr;
	ID3D9NvrExtBindlessPipeline* sOuterShadowOpaquePipe = nullptr;
	ID3D9NvrExtBindlessPipeline* sOuterShadowAlphaPipe  = nullptr;
	ID3D9NvrExtBindlessPipeline* sCubeShadowOpaquePipe    = nullptr;
	ID3D9NvrExtBindlessPipeline* sCubeShadowAlphaPipe     = nullptr;
	ID3D9NvrExtBindlessPipeline* sCubeShadowMinOpaquePipe = nullptr;
	ID3D9NvrExtBindlessPipeline* sCubeShadowMinAlphaPipe  = nullptr;
	ID3D9NvrExtBindlessPipeline* sReflCubeOpaquePipe      = nullptr;
	ID3D9NvrExtBindlessPipeline* sReflCubeAlphaPipe       = nullptr;
	ID3D9NvrExtBindlessPipeline* sOuterReflCubeOpaquePipe = nullptr;
	ID3D9NvrExtBindlessPipeline* sOuterReflCubeAlphaPipe  = nullptr;
	ID3D9NvrExtPipeline*         sHizBasePipe      = nullptr;
	ID3D9NvrExtPipeline*         sHizMipPipe       = nullptr;
	ID3D9NvrExtPipeline*         sCull1Pipe        = nullptr;
	ID3D9NvrExtPipeline*         sCull2Pipe        = nullptr;
	ID3D9NvrExtPipeline*         sGrassCullPipe    = nullptr;
	ID3D9NvrExtPipeline*         sGrassTerrainPipe = nullptr;
	ID3D9NvrExtBindlessPipeline* sGrassDrawPipe    = nullptr;
	ID3D9NvrExtBindlessPipeline* sGrassShadowPipe  = nullptr;
	ID3D9NvrExtBindlessPipeline* sLeafDrawPipe     = nullptr;
	ID3D9NvrExtBindlessPipeline* sBlendAlphaPipe   = nullptr;
	ID3D9NvrExtBindlessPipeline* sBlendAddPipe     = nullptr;
	ID3D9NvrExtBindlessPipeline* sBlendMulPipe     = nullptr;
	ID3D9NvrExtBuffer*           sBlendInstBuf     = nullptr;
	ID3D9NvrExtBuffer*           sBlendIndirectBuf = nullptr;
	bool                         sBlendPipeReady   = false;
	bool                         sBlendActive      = false;
	bool                         sBlendFrameValid  = false;
	GpuWorldFrame                sLastWorldFrame   = {};
	UInt32                       sBlendClaimed     = 0u;
	constexpr UInt32             kMaxBlendInstances = 4096u;

	ID3D9NvrExtBuffer*           sVertexBuf        = nullptr;
	ID3D9NvrExtBuffer*           sIndexBuf         = nullptr;
	ID3D9NvrExtBuffer*           sInstanceBuf      = nullptr;
	ID3D9NvrExtBuffer*           sOuterInstBuf     = nullptr;
	ID3D9NvrExtBuffer*           sMaterialBuf      = nullptr;
	ID3D9NvrExtBuffer*           sBoneBufs[2]      = { nullptr, nullptr };
	UInt32                       sBoneRing         = 0u;
	ID3D9NvrExtBuffer*           sBoneBuf          = nullptr;
	ID3D9NvrExtBuffer*           sPrevBoneBuf      = nullptr;
	ID3D9NvrExtBindlessPipeline* sMotionPipe       = nullptr;
	ID3D9NvrExtBuffer*           sMotionInstBuf    = nullptr;
	ID3D9NvrExtBuffer*           sMotionIndBuf     = nullptr;
	bool                         sMotionReady      = false;
	ID3D9NvrExtBuffer*           sFrameBuf         = nullptr;
	ID3D9NvrExtBuffer*           sIndirectBuf      = nullptr;
	ID3D9NvrExtBuffer*           sCountBuf         = nullptr;
	ID3D9NvrExtBuffer*           sOuterFrameBuf    = nullptr;
	ID3D9NvrExtBuffer*           sOuterIndirectBuf = nullptr;
	ID3D9NvrExtBuffer*           sOuterCountBuf    = nullptr;
	ID3D9NvrExtBuffer*           sRing0InstBuf     = nullptr;
	ID3D9NvrExtBuffer*           sRing0FrameBuf    = nullptr;
	ID3D9NvrExtBuffer*           sRing0IndirectBuf = nullptr;
	ID3D9NvrExtBuffer*           sRing0CountBuf    = nullptr;
	ID3D9NvrExtBuffer*           sRing0RejectedBuf = nullptr;
	ID3D9NvrExtBuffer*           sRing0ShadowFrameBuf = nullptr;
	ID3D9NvrExtBuffer*           sRing0ShadowIndBuf   = nullptr;
	ID3D9NvrExtBuffer*           sRing0ShadowCountBuf = nullptr;
	ID3D9NvrExtPipeline*         sRing0ShadowCullPipe = nullptr;
	ID3D9NvrExtBindlessPipeline* sRing0ShadowOpaquePipe = nullptr;
	ID3D9NvrExtBindlessPipeline* sRing0ShadowAlphaPipe  = nullptr;
	bool                         sRing0Ready       = false;
	bool                         sRing0ShadowReady = false;
	bool                         sRing0Active      = false;
	bool                         sRing0TickedThisFrame = false;
	UInt32                       sCompanionFogClaimed = 0u;
	UInt32                       sCompanionEnvClaimed = 0u;
	UInt32                       sNoLightClaimed      = 0u;
	UInt32                       sLandFadeSkipped     = 0u;
	UInt32                       sRing0Claimed        = 0u;
	UInt32                       sRing0AccumSkipped   = 0u;
	UInt32                       sRing0HizActive      = 0u;
	UInt32                       sRing0ShadowCascades = 0u;
	UInt32                       sRing0ShadowSkipped  = 0u;
	double                       sRing0MsSum          = 0.0;
	ID3D9NvrExtBuffer*           sRejectedBuf      = nullptr;
	ID3D9NvrExtBuffer*           sMidHizBuf        = nullptr;
	ID3D9NvrExtBuffer*           sGrassHizBuf      = nullptr;
	ID3D9NvrExtBuffer*           sDummyHizBuf      = nullptr;
	ID3D9NvrExtBuffer*           sShadowInstBuf    = nullptr;
	ID3D9NvrExtBuffer*           sShadowIndBuf     = nullptr;
	ID3D9NvrExtBuffer*           sShadowBoneBuf    = nullptr;
	ID3D9NvrExtBuffer*           sReflCubeParamsBuf = nullptr;
	ID3D9NvrExtBuffer*           sGrassFrameBuf    = nullptr;
	ID3D9NvrExtBuffer*           sGrassBatchBuf    = nullptr;
	ID3D9NvrExtBuffer*           sGrassTuftBuf     = nullptr;
	ID3D9NvrExtBuffer*           sGrassVisBuf      = nullptr;
	ID3D9NvrExtBuffer*           sGrassIndBuf      = nullptr;
	ID3D9NvrExtBuffer*           sGrassCountBuf    = nullptr;
	ID3D9NvrExtBuffer*           sGrassTerrainBuf  = nullptr;
	ID3D9NvrExtBuffer*           sGrassChunkBuf    = nullptr; // GDW-10: flat 1D (batchIdx, tuftOffset) chunk table
	ID3D9NvrExtBuffer*           sGrassCountRb     = nullptr;
	constexpr UInt32             kGrassTerrainW    = 240u;
	constexpr UInt32             kGrassTerrainH    = 135u;
	constexpr UInt32             kGrassTerrainBytes = kGrassTerrainW * kGrassTerrainH * 16u;
	ID3D9NvrExtBuffer*           sLeafFrameBuf     = nullptr;
	ID3D9NvrExtBuffer*           sLeafInstBuf      = nullptr;
	ID3D9NvrExtBuffer*           sLeafVertBuf      = nullptr;
	ID3D9NvrExtBuffer*           sLeafIdxBuf       = nullptr;
	ID3D9NvrExtBuffer*           sLeafDataBuf      = nullptr;
	ID3D9NvrExtBuffer*           sLeafIndBuf       = nullptr;
	ID3D9NvrExtBuffer*           sLeafCountBuf     = nullptr;
	ID3D9NvrExtBuffer*           sStatsRb[4]       = {};

	bool                         sGrassReady       = false;
	bool                         sGrassInitAttempted = false;
	bool                         sLeafReady        = false;
	bool                         sLeafInitAttempted  = false;
	bool                         sLeafActive       = false;
	bool                         sObjDisplaceLive  = false;
	bool                         sReflCubeReady    = false;
	bool                         sGrassRbQueued    = false;
	bool                         sGrassRbLogged    = false;

	bool                         sHasCoatedInsts      = false;
	struct PendingPayloadState {
		bool               valid = false;
		bool               hasNear = false;
		bool               hasOuter = false;
		bool               runTwoPass = false;
		bool               hasCoated = false;
		bool               reversed = false;
		UINT               activeX = 0u, activeY = 0u, activeW = 0u, activeH = 0u;
		UINT               d0W = 0u, d0H = 0u;
		UINT               opBackCount = 0u, opTwoCount = 0u, alBackCount = 0u, alTwoCount = 0u;
		UINT               outerTotal = 0u;
		GpuWorldFrame      nearFrame = {};
		ID3D9NvrExtBuffer* prevHizBuf = nullptr;
	};
	PendingPayloadState          sPendingPayload      = {};
	bool                         sOuterMatDirty       = false;
	std::vector<MaterialResolver::GpuMaterialDesc>     sOuterMatDescs;
	std::unordered_map<UInt64, std::vector<UInt32>>    sOuterMatMap;
	std::vector<MaterialResolver::GpuMaterialDesc>     sInnerMatDescs;
	struct InnerMatSlot { UInt64 hash; UInt32 relIdx; UInt32 gen; };
	constexpr UInt32 kInnerMatTableSize = 16384u; // >= 2x (kMaxTotalMaterials - kMaxOuterMaterials)
	std::vector<InnerMatSlot> sInnerMatTable;
	UInt32 sInnerMatGen = 1u;

	void ResetInnerMatTable() {
		if (sInnerMatTable.empty()) return;
		if (++sInnerMatGen == 0u) {
			sInnerMatGen = 1u;
			std::memset(sInnerMatTable.data(), 0, sInnerMatTable.size() * sizeof(InnerMatSlot));
		}
	}

	void InitMatDefault(std::vector<MaterialResolver::GpuMaterialDesc>& descs, std::unordered_map<UInt64, std::vector<UInt32>>& map) {
		descs.clear();
		map.clear();
		MaterialResolver::GpuMaterialDesc def = {};
		def.roughMin = -1.0f;
		def.roughMax = -1.0f;
		def.reflMult = 1.0f;
		descs.push_back(def);
	}

	UInt32 AllocOuterMaterial(const MaterialResolver::GpuMaterialDesc& desc) {
		if (sOuterMatDescs.empty()) InitMatDefault(sOuterMatDescs, sOuterMatMap);
		const UInt64 h = MaterialResolver::HashGpuDesc(desc);
		auto it = sOuterMatMap.find(h);
		if (it != sOuterMatMap.end()) {
			for (UInt32 idx : it->second) {
				if (idx < sOuterMatDescs.size() && std::memcmp(&sOuterMatDescs[idx], &desc, sizeof(desc)) == 0)
					return idx;
			}
		}
		if (sOuterMatDescs.size() >= kMaxOuterMaterials) return 0u;
		const UInt32 idx = (UInt32)sOuterMatDescs.size();
		sOuterMatDescs.push_back(desc);
		sOuterMatMap[h].push_back(idx);
		sOuterMatDirty = true;
		return idx;
	}

	UInt32 AllocInnerMaterial(const MaterialResolver::GpuMaterialDesc& desc) {
		if (desc.coatSlot != 0u) sHasCoatedInsts = true;
		const UInt32 cap = kMaxTotalMaterials - kMaxOuterMaterials;
		if (sInnerMatTable.empty()) {
			sInnerMatTable.assign(kInnerMatTableSize, InnerMatSlot {});
			sInnerMatGen = 1u;
		}
		const UInt64 h = MaterialResolver::HashGpuDesc(desc);
		const UInt32 mask = kInnerMatTableSize - 1u;
		UInt32 slot = (UInt32)(h ^ (h >> 32)) & mask;
		for (UInt32 step = 0u; step < kInnerMatTableSize; step++) {
			InnerMatSlot& s = sInnerMatTable[slot];
			if (s.gen != sInnerMatGen) {
				if (sInnerMatDescs.size() >= cap) return 0u;
				const UInt32 relIdx = (UInt32)sInnerMatDescs.size();
				sInnerMatDescs.push_back(desc);
				s.hash   = h;
				s.relIdx = relIdx;
				s.gen    = sInnerMatGen;
				return kMaxOuterMaterials + relIdx;
			}
			if (s.hash == h && s.relIdx < sInnerMatDescs.size() &&
				std::memcmp(&sInnerMatDescs[s.relIdx], &desc, sizeof(desc)) == 0) {
				return kMaxOuterMaterials + s.relIdx;
			}
			slot = (slot + 1u) & mask;
		}
		return 0u;
	}

	UINT                         sMidHizElems   = 0;
	UINT                         sGrassHizElems = 0;
	bool                         sRbPending[4] = {};
	UInt32                       sFrameCounter = 0;

	bool                         sInitAttempted    = false;
	bool                         sReady            = false;
	bool                         sListReady        = false;
	bool                         sWarnedUnavail    = false;
	bool                         sInitedResources  = false;

	// Mega-buffer & texture pool state
	std::unordered_map<MeshKey, CachedMesh, MeshKeyHash> sMeshCache;
	struct RetiredBindlessSlot {
		UINT   slot;
		UInt32 readyFrame;
	};
	struct RetiredAlphaMipTex {
		IDirect3DTexture9* tex;
		UInt32             readyFrame;
	};
	SpanAllocator                sVertAlloc;
	SpanAllocator                sIdxAlloc;
	std::vector<RetiredMeshSpan> sRetiredMeshSpans;
	std::vector<RetiredBindlessSlot> sRetiredBindlessSlots;
	std::vector<RetiredAlphaMipTex>  sRetiredAlphaMipTexes;
	UInt32                       sRetiredVerts = 0u;
	UInt32                       sRetiredIndices = 0u;
	UInt32                       sInnerFrameSeq = 0;
	UInt32                       sTextureSlots = 0;
	TESObjectCELL*               sLastCell     = nullptr;
	TESWorldSpace*               sLastWorldSpace = nullptr;
	bool                         sLastInterior = false;
	LiveStats                    sLastCellStats = {};

	// Scratch buffers for mesh upload
	std::vector<GpuWorldVertex>  sTmpVerts;
	std::vector<UInt32>          sTmpIndices;

	static inline UInt32 HashPtr32(const void* p) {
		UInt32 h = (UInt32)(uintptr_t)p;
		h ^= h >> 16; h *= 0x7feb352du;
		h ^= h >> 15; h *= 0x846ca68bu;
		h ^= h >> 16;
		return h;
	}

	// Cache-friendly open-addressing pointer set (O(1) generation-stamped Clear, 1-cycle empty check, L1/L2-sized with 2x grow).
	struct FlatPtrSet {
		static constexpr UInt32 kMaxCap = 131072u;
		struct Slot { const void* key; UInt32 gen; };
		std::vector<Slot> slots;
		UInt32 cap = 0u;
		UInt32 mask = 0u;
		UInt32 initCap = 2048u;
		UInt32 gen = 0u;
		UInt32 count = 0u;

		explicit FlatPtrSet(UInt32 initialCap = 2048u) : initCap(initialCap) {}

		void Clear() {
			count = 0u;
			if (slots.empty()) return;
			if (++gen == 0u) {
				gen = 1u;
				std::memset(slots.data(), 0, slots.size() * sizeof(Slot));
			}
		}

		void Grow(UInt32 newCap) {
			std::vector<Slot> next(newCap, { nullptr, 0u });
			const UInt32 newMask = newCap - 1u;
			const UInt32 g = gen ? gen : 1u;
			for (UInt32 i = 0u; i < cap; i++) {
				if (slots[i].gen != g) continue;
				const void* key = slots[i].key;
				UInt32 idx = HashPtr32(key) & newMask;
				while (next[idx].gen == g) idx = (idx + 1u) & newMask;
				next[idx] = { key, g };
			}
			slots.swap(next);
			cap = newCap;
			mask = newMask;
			gen = g;
		}

		void Insert(const void* p) {
			if (!p) return;
			if (slots.empty()) {
				cap = initCap;
				mask = cap - 1u;
				slots.assign(cap, { nullptr, 0u });
				gen = 1u;
			} else if ((count + 1u) * 2u >= cap && cap < kMaxCap) {
				Grow(cap * 2u);
			}
			UInt32 idx = HashPtr32(p) & mask;
			for (UInt32 step = 0u; step < cap; step++) {
				Slot& s = slots[idx];
				if (s.gen != gen) {
					s.key = p;
					s.gen = gen;
					count++;
					return;
				}
				if (s.key == p) return;
				idx = (idx + 1u) & mask;
			}
		}

		bool Contains(const void* p) const {
			if (!count || !p) return false;
			UInt32 idx = HashPtr32(p) & mask;
			for (UInt32 step = 0u; step < cap; step++) {
				const Slot& s = slots[idx];
				if (s.gen != gen) return false;
				if (s.key == p) return true;
				idx = (idx + 1u) & mask;
			}
			return false;
		}
	};

	// Frame-local generation-stamped NiSourceTexture* -> bindless slot cache (cleared every BeginFrame; no ABA risk).
	struct FrameTexCache {
		static constexpr UInt32 kCap        = 16384u;
		static constexpr UInt32 kMask       = kCap - 1u;
		static constexpr UInt32 kMaxEntries = kCap / 2u;
		struct Slot { const NiSourceTexture* key; UINT val; UInt32 gen; };
		std::vector<Slot> slots;
		UInt32 gen   = 0u;
		UInt32 count = 0u;

		void Clear() {
			count = 0u;
			if (slots.empty()) return;
			if (++gen == 0u) {
				gen = 1u;
				std::memset(slots.data(), 0, slots.size() * sizeof(Slot));
			}
		}

		bool Find(const NiSourceTexture* tex, UINT& outVal) const {
			if (!tex || slots.empty() || gen == 0u) return false;
			UInt32 idx = HashPtr32(tex) & kMask;
			for (UInt32 step = 0u; step < kCap; step++) {
				const Slot& s = slots[idx];
				if (s.gen != gen) return false;
				if (s.key == tex) {
					outVal = s.val;
					return true;
				}
				idx = (idx + 1u) & kMask;
			}
			return false;
		}

		void Insert(const NiSourceTexture* tex, UINT val) {
			if (!tex || count >= kMaxEntries) return;
			if (slots.empty()) {
				slots.assign(kCap, { nullptr, 0u, 0u });
				gen = 1u;
			}
			UInt32 idx = HashPtr32(tex) & kMask;
			for (UInt32 step = 0u; step < kCap; step++) {
				Slot& s = slots[idx];
				if (s.gen != gen) {
					s.key = tex;
					s.val = val;
					s.gen = gen;
					count++;
					return;
				}
				if (s.key == tex) {
					s.val = val;
					return;
				}
				idx = (idx + 1u) & kMask;
			}
		}
	};

	template<typename PtrT, typename ValT, UInt32 kCap>
	struct FlatGenPtrMap {
		static_assert((kCap & (kCap - 1u)) == 0u, "kCap must be power of 2");
		static constexpr UInt32 kMask = kCap - 1u;
		static constexpr UInt32 kMaxEntries = (kCap * 3u) / 4u;
		struct Slot { const PtrT* key; ValT val; UInt32 gen; };
		std::vector<Slot> slots;
		UInt32 gen   = 0u;
		UInt32 count = 0u;

		void Clear() {
			count = 0u;
			if (slots.empty()) return;
			if (++gen == 0u) {
				gen = 1u;
				std::memset(slots.data(), 0, slots.size() * sizeof(Slot));
			}
		}

		void Release() {
			slots.clear();
			gen   = 0u;
			count = 0u;
		}

		const ValT* Find(const PtrT* key) const {
			if (!key || slots.empty() || gen == 0u) return nullptr;
			UInt32 idx = HashPtr32(key) & kMask;
			for (UInt32 step = 0u; step < kCap; step++) {
				const Slot& s = slots[idx];
				if (s.gen != gen) return nullptr;
				if (s.key == key) return &s.val;
				idx = (idx + 1u) & kMask;
			}
			return nullptr;
		}

		void InsertOrAssign(const PtrT* key, const ValT& val) {
			if (!key) return;
			if (slots.empty()) {
				slots.assign(kCap, Slot {});
				gen = 1u;
			}
			UInt32 idx = HashPtr32(key) & kMask;
			for (UInt32 step = 0u; step < kCap; step++) {
				Slot& s = slots[idx];
				if (s.gen != gen) {
					if (count >= kMaxEntries) return;
					s.key = key;
					s.val = val;
					s.gen = gen;
					count++;
					return;
				}
				if (s.key == key) {
					s.val = val;
					return;
				}
				idx = (idx + 1u) & kMask;
			}
		}
	};

	// Per-frame planned work
	std::vector<GpuWorldInstance> sInstances;
	std::vector<float>           sBones;
	std::vector<float>           sPrevBones;
	std::vector<float>           sTmpSkinBones;

	// Phase 7: Compact open-addressed per-geometry motion history for pure-Vulkan GDW ObjectMotion (zero heap allocs/frame).
	struct MotionHistEntry {
		const NiGeometry* geo = nullptr;
		const void*       data = nullptr;
		const void*       skin = nullptr;
		const void*       parent = nullptr;
		UInt32            seen = 0u;
		bool              skinned = false;
		UInt8             partCount = 0u;
		NiTransform       curXf = {};
		float             curRow[12] = {};
		UInt16            partBoneBase[16] = {};
		UInt16            partBoneCount[16] = {};
	};
	struct FlatMotionHistMap {
		static constexpr UInt32 kCap = 8192u;
		static constexpr UInt32 kMask = kCap - 1u;
		std::vector<MotionHistEntry> slots;
		UInt32 count = 0u;
		UInt32 lastPruneFrame = 0u;

		void EnsureInit() {
			if (slots.empty()) slots.resize(kCap);
		}
		void Clear() {
			if (!slots.empty()) {
				for (auto& s : slots) s.geo = nullptr;
			}
			count = 0u;
		}
		void Release() {
			slots.clear();
			slots.shrink_to_fit();
			count = 0u;
		}
		void Prune(UInt32 curFrame) {
			if (slots.empty() || count == 0u) return;
			std::vector<MotionHistEntry> keep;
			keep.reserve(count);
			for (const auto& s : slots) {
				if (s.geo && (curFrame - s.seen) <= 60u)
					keep.push_back(s);
			}
			for (auto& s : slots) s.geo = nullptr;
			count = 0u;
			for (const auto& k : keep) {
				UInt32 idx = ((UInt32)(((uintptr_t)k.geo >> 4) * 2654435761u)) & kMask;
				for (UInt32 p = 0u; p < kCap; p++) {
					MotionHistEntry& dst = slots[idx];
					if (!dst.geo) { dst = k; count++; break; }
					idx = (idx + 1u) & kMask;
				}
			}
			lastPruneFrame = curFrame;
		}
		MotionHistEntry* FindOrInsert(const NiGeometry* geo, UInt32 curFrame) {
			EnsureInit();
			if (count > (kCap * 3u) / 4u) Prune(curFrame);
			if (count >= kCap - 16u) return nullptr;
			UInt32 idx = ((UInt32)(((uintptr_t)geo >> 4) * 2654435761u)) & kMask;
			for (UInt32 p = 0u; p < 128u; p++) {
				MotionHistEntry& s = slots[idx];
				if (s.geo == geo) return &s;
				if (!s.geo) {
					s = {};
					s.geo = geo;
					count++;
					return &s;
				}
				idx = (idx + 1u) & kMask;
			}
			return nullptr;
		}
	};
	FlatMotionHistMap                    sMotionHist;
	std::vector<GpuMotionEntry>          sMotionEntries;
	std::vector<DrawIndexedIndirectCmd>  sMotionCmdsBack;
	std::vector<DrawIndexedIndirectCmd>  sMotionCmdsTwo;
	std::vector<DrawIndexedIndirectCmd>  sMotionCmdsPack;
	double                               sCamOrigin[3] = {};
	bool                                 sMotionPrevValid = false;
	UInt32                               sMotionPrevFrame = 0xFFFFFFFFu;
	UInt32                               sMotionPrevBoneSlot = 0u;
	double                               sMotionPrevCam[3] = { 0.0, 0.0, 0.0 };
	bool                                 sWorldDrawnThisFrame = false;
	bool                                 sWorldMsaa = false;
	bool                                 sLastWorldMsaa = false;
	UINT                                 sWorldVpX = 0u, sWorldVpY = 0u, sWorldVpW = 0u, sWorldVpH = 0u;
	UInt32                               sWorldInstCount = 0u;
	UInt32                               sMotionDrawnCount = 0u;

	inline bool IsMotionFastPathReady() {
		return sMotionReady && sMotionPipe && sMotionInstBuf && sMotionIndBuf &&
			sBoneBufs[0] && sBoneBufs[1] && !sLastWorldMsaa && !TAAEffect::UpscaledBeforeEffects();
	}

	inline bool MotionBonesMovedSlice(const float* curB, const float* prevB, UInt32 boneCount, const D3DXVECTOR3& camDelta, float minMove) {
		const float rotThresh = minMove / ObjectMotion::BoneReach;
		for (UInt32 b = 0u; b < boneCount; b++) {
			const float* n = curB + (size_t)b * 12u;
			const float* p = prevB + (size_t)b * 12u;
			for (int r = 0; r < 3; r++) {
				for (int k = 0; k < 3; k++)
					if (fabsf(n[r * 4 + k] - p[r * 4 + k]) > rotThresh) return true;
				const float dt = (n[r * 4 + 3] + (&camDelta.x)[r]) - p[r * 4 + 3];
				if (fabsf(dt) > minMove) return true;
			}
		}
		return false;
	}

	inline void TrackMotionInGdwRigid(NiGeometry* g, const NiTransform& xf, const GpuWorldInstance& inst, UInt32 instIdx) {
		const UInt32 frame = TheFrameRateManager ? TheFrameRateManager->FrameNumber : 0u;
		MotionHistEntry* e = sMotionHist.FindOrInsert(g, frame);
		if (!e) return;
		if (e->seen == frame) return;
		const void* data = g->geomData;
		const void* skin = g->skinInstance;
		const void* parent = g->m_parent;
		const bool other = e->seen != 0u && (e->data != data || e->skin != skin || e->parent != parent);
		e->data = data; e->skin = skin; e->parent = parent;
		const bool reused = other && ObjectMotion::IdentityCheck;
		if (reused) ObjectMotion::Reused++;
		const bool hasPrev = (e->seen == frame - 1u) && sMotionPrevValid && (sMotionPrevFrame == frame - 1u) && !e->skinned && !reused;
		const NiTransform prevXf = e->curXf;
		float prevRow[12];
		if (hasPrev) std::memcpy(prevRow, e->curRow, sizeof(prevRow));

		e->skinned = false;
		e->partCount = 0u;
		e->curXf = xf;
		std::memcpy(&e->curRow[0], inst.row0, 4u * sizeof(float));
		std::memcpy(&e->curRow[4], inst.row1, 4u * sizeof(float));
		std::memcpy(&e->curRow[8], inst.row2, 4u * sizeof(float));
		e->seen = frame;
		ObjectMotion::Noted++;
		if (!hasPrev || sMotionEntries.size() >= kMaxMotionInstances) return;

		const D3DXVECTOR3 camCur((float)sCamOrigin[0], (float)sCamOrigin[1], (float)sCamOrigin[2]);
		const float dist = ObjectMotion::CamDist(g, camCur);
		if (ObjectMotion::SkipTinyDistant(g, dist)) return;
		const float minMove = ObjectMotion::EffMinMove(dist);
		const float reach = g->m_kWorldBound ? g->m_kWorldBound->Radius : 64.0f;
		if (!ObjectMotion::TransformDiffers(prevXf, xf, reach, minMove)) return;

		if (ObjectMotion::SkipCameraFollow) {
			const float mx = (float)(sCamOrigin[0] - sMotionPrevCam[0]);
			const float my = (float)(sCamOrigin[1] - sMotionPrevCam[1]);
			const float mz = (float)(sCamOrigin[2] - sMotionPrevCam[2]);
			NiTransform carried = prevXf;
			carried.pos.x += mx; carried.pos.y += my; carried.pos.z += mz;
			if (!ObjectMotion::TransformDiffers(carried, xf, reach, minMove)) {
				ObjectMotion::CameraFollowers++;
				return;
			}
			const NiBound* bound = g->m_kWorldBound;
			const float camMove2 = mx * mx + my * my + mz * mz;
			if (bound && bound->Radius > 512.0f && camMove2 > ObjectMotion::MinMove * ObjectMotion::MinMove) {
				const float px = carried.pos.x - xf.pos.x, py = carried.pos.y - xf.pos.y, pz = carried.pos.z - xf.pos.z;
				const float tol = 2.0f * ObjectMotion::MinMove + 0.02f * sqrtf(camMove2);
				if (px * px + py * py + pz * pz <= tol * tol) {
					ObjectMotion::CameraFollowers++;
					return;
				}
			}
		}

		const UInt32 motionIdx = (UInt32)sMotionEntries.size();
		GpuMotionEntry me = {};
		std::memcpy(me.prevRow0, &prevRow[0], 4u * sizeof(float));
		std::memcpy(me.prevRow1, &prevRow[4], 4u * sizeof(float));
		std::memcpy(me.prevRow2, &prevRow[8], 4u * sizeof(float));
		me.meta[0] = instIdx;
		me.meta[1] = 0u;
		me.meta[2] = 0u;
		me.meta[3] = 0u;
		sMotionEntries.push_back(me);

		DrawIndexedIndirectCmd cmd = {};
		cmd.indexCount    = inst.geom[1];
		cmd.instanceCount = 1u;
		cmd.firstIndex    = inst.geom[0];
		cmd.vertexOffset  = (SInt32)inst.geom[2];
		cmd.firstInstance = motionIdx;
		if (inst.geom[3] & kFlagTwoSided) sMotionCmdsTwo.push_back(cmd);
		else sMotionCmdsBack.push_back(cmd);
	}

	inline void TrackMotionInGdwSkinned(NiGeometry* g, UInt32 partCount, const UInt32 instBase,
		const UInt16 partBoneBases[16], const UInt16 partBoneCounts[16]) {
		const UInt32 frame = TheFrameRateManager ? TheFrameRateManager->FrameNumber : 0u;
		MotionHistEntry* e = sMotionHist.FindOrInsert(g, frame);
		if (!e) return;
		if (e->seen == frame) return;
		const void* data = g->geomData;
		const void* skin = g->skinInstance;
		const void* parent = g->m_parent;
		const bool other = e->seen != 0u && (e->data != data || e->skin != skin || e->parent != parent);
		e->data = data; e->skin = skin; e->parent = parent;
		const bool reused = other && ObjectMotion::IdentityCheck;
		if (reused) ObjectMotion::Reused++;
		const bool hasPrev = (e->seen == frame - 1u) && sMotionPrevValid && (sMotionPrevFrame == frame - 1u) &&
			e->skinned && !reused && (e->partCount == partCount);
		UInt16 prevBases[16] = {};
		UInt16 prevCounts[16] = {};
		if (hasPrev) {
			std::memcpy(prevBases, e->partBoneBase, partCount * sizeof(UInt16));
			std::memcpy(prevCounts, e->partBoneCount, partCount * sizeof(UInt16));
		}

		e->skinned = true;
		e->partCount = (UInt8)partCount;
		for (UInt32 p = 0u; p < partCount; p++) {
			e->partBoneBase[p]  = partBoneBases[p];
			e->partBoneCount[p] = partBoneCounts[p];
		}
		e->seen = frame;
		ObjectMotion::Noted++;
		if (!hasPrev || sMotionEntries.size() + partCount > kMaxMotionInstances) return;

		const D3DXVECTOR3 camCur((float)sCamOrigin[0], (float)sCamOrigin[1], (float)sCamOrigin[2]);
		const float dist = ObjectMotion::CamDist(g, camCur);
		if (ObjectMotion::SkipTinyDistant(g, dist)) return;
		const float minMove = ObjectMotion::EffMinMove(dist);
		const D3DXVECTOR3 camDelta(
			(float)(sCamOrigin[0] - sMotionPrevCam[0]),
			(float)(sCamOrigin[1] - sMotionPrevCam[1]),
			(float)(sCamOrigin[2] - sMotionPrevCam[2]));

		const size_t prevTotalBones = sPrevBones.size() / 12u;
		const size_t curTotalBones  = sBones.size() / 12u;
		bool anyMoved = false;
		for (UInt32 p = 0u; p < partCount; p++) {
			if (prevCounts[p] != partBoneCounts[p]) return;
			if ((size_t)prevBases[p] + prevCounts[p] > prevTotalBones) return;
			if ((size_t)partBoneBases[p] + partBoneCounts[p] > curTotalBones) return;
			if (!anyMoved && MotionBonesMovedSlice(
				&sBones[(size_t)partBoneBases[p] * 12u],
				&sPrevBones[(size_t)prevBases[p] * 12u],
				partBoneCounts[p], camDelta, minMove)) {
				anyMoved = true;
			}
		}
		if (!anyMoved) return;

		for (UInt32 p = 0u; p < partCount; p++) {
			const GpuWorldInstance& pi = sInstances[instBase + p];
			const UInt32 motionIdx = (UInt32)sMotionEntries.size();
			GpuMotionEntry me = {};
			me.meta[0] = instBase + p;
			me.meta[1] = prevBases[p];
			me.meta[2] = kFlagSkinned;
			me.meta[3] = 0u;
			sMotionEntries.push_back(me);

			DrawIndexedIndirectCmd cmd = {};
			cmd.indexCount    = pi.geom[1];
			cmd.instanceCount = 1u;
			cmd.firstIndex    = pi.geom[0];
			cmd.vertexOffset  = (SInt32)pi.geom[2];
			cmd.firstInstance = motionIdx;
			if (pi.geom[3] & kFlagTwoSided) sMotionCmdsTwo.push_back(cmd);
			else sMotionCmdsBack.push_back(cmd);
		}
	}
	FlatPtrSet                   sClaimedPasses{ 16384u };
	FlatPtrSet                   sClaimedAdGeom{ 2048u };
	FlatPtrSet                   sClaimedL30Geom{ 2048u };
	FlatPtrSet                   sClaimedSkinGeom{ 2048u };
	FlatPtrSet                   sClaimedParallaxGeom{ 2048u };
	FlatPtrSet                   sClaimedBlendPasses{ 2048u };
	std::vector<GpuWorldInstance> sBlendInsts;
	std::vector<DrawIndexedIndirectCmd> sBlendCmds;
	FrameTexCache                sFrameTexCache;
	FlatGenPtrMap<IDirect3DTexture9, UINT, 4096u> sFrameRawTexCache;
	struct CachedMesh;
	struct GeoClaimCacheEntry {
		const void* gd = nullptr;
		const void* buffData = nullptr;
		const void* shade = nullptr;
		const void* shader = nullptr;
		const void* parent = nullptr;
		UInt32 fl0 = 0u;
		UInt32 fl1 = 0u;
		const NiSourceTexture* diff = nullptr;
		CachedMesh* cachedMesh = nullptr;
		UInt32 meshEpoch = 0u;
		UInt32 meshMissFrame = 0u;
		bool isSkinned = false;
		bool hasOuterRef = false;
		UInt32 outerRefFid = 0u;
		bool hangsOnSkeleton = false;
		bool hasMatInfo = false;
		MaterialInfo matInfo = {};
	};
	// Phase 5: compact flat open-addressed index table + dense pool replacing std::unordered_map<const NiGeometry*, GeoClaimCacheEntry>
	// (0 per-node heap allocs, O(1) generation-bumped clear, ~128 KB table footprint on 32-bit VAS).
	struct FlatGeoClaimMap {
		static constexpr UInt32 kSlots = 16384u;
		static constexpr UInt32 kMask  = kSlots - 1u;
		static constexpr UInt32 kMaxEntries = 10240u;
		struct Slot { const NiGeometry* key; UInt16 idx; UInt16 gen; };
		Slot slots[kSlots] = {};
		std::vector<GeoClaimCacheEntry> pool;
		UInt16 gen = 1u;
		void clear() {
			pool.clear();
			if (++gen == 0u) { std::memset(slots, 0, sizeof(slots)); gen = 1u; }
		}
		size_t size() const { return pool.size(); }
		GeoClaimCacheEntry& FindOrInsert(const NiGeometry* key) {
			if (pool.size() >= kMaxEntries) clear();
			UInt32 idx = HashPtr32(key) & kMask;
			for (UInt32 p = 0u; p < kSlots; p++) {
				Slot& s = slots[idx];
				if (s.gen != gen) {
					const UInt16 newIdx = (UInt16)pool.size();
					pool.emplace_back();
					s.key = key;
					s.idx = newIdx;
					s.gen = gen;
					return pool[newIdx];
				}
				if (s.key == key) return pool[s.idx];
				idx = (idx + 1u) & kMask;
			}
			clear();
			return FindOrInsert(key);
		}
	};
	UInt32 sMeshPoolEpoch = 1u;
	std::unordered_map<IDirect3DBaseTexture9*, UINT> sSteadyTexSlots;
	FlatGeoClaimMap              sGeoClaimCache;
	UInt32                       sGeoClaimCacheRev = 0u;
	UInt32                       sGeoClaimCacheMatRev = 0u;
	UInt64                       sGeoClaimCacheDynKey = 0ull;
	bool                         sUseHdr       = false;
	float                        sHdrEmitScale = 1.0f;
	UInt32                       sClaimedCount  = 0;
	bool                         sHasSunClaimed = false;
	UInt32                       sSkinnedClaimed = 0;
	UInt32                       sSkinnedParts  = 0;
	UInt32                       sFallbackCount = 0;
	UInt32                       sFallbackReasons[FbReasonCount] = {};
	UInt32                       sSkipMatSub[7] = {};
	UInt32                       sSkipFl0Bits[32] = {};
	UInt32                       sSkipFl1Bits[32] = {};
	constexpr UInt32             kMaxUnclaimedSlots = 32u;
	UnclaimedPassStat            sUnclaimed[kMaxUnclaimedSlots] = {};
	UInt32                       sUnclaimedN = 0u;
	UInt32                       sLeafClaimed = 0u;
	UInt32                       sLeafFallback = 0u;
	double                       sLeafMsSum = 0.0;
	FlatPtrSet                   sClaimedLeafPasses;

	bool UploadBufferChunked(ID3D9NvrExt* ext, ID3D9NvrExtBuffer* buf, UINT offset, const void* data, UINT bytes);

	struct CachedLeafMesh {
		UInt32 firstIndex = 0u;
		UInt32 indexCount = 0u;
		UInt32 vertexOffset = 0u;
		const NiGeometryData* gd = nullptr;
		const NiGeometryBufferData* bd = nullptr;
		UInt32 vertCount = 0u;
		UInt32 lastUsedFrame = 0u;
	};
	// GDW-01: Key leaf mesh cache on full MeshKey (bd, vb0, ib, vertCount, triCount, baseVertexIndex)
	// and key leaf table cache on FNV-1a 64-bit content hash of the 48 vec4s instead of raw pointer identity.
	std::unordered_map<MeshKey, CachedLeafMesh, MeshKeyHash> sLeafMeshCache;
	struct CachedLeafTable {
		UInt32 offset = 0u;
		UInt32 count = 0u;
		UInt64 hash = 0ull;
	};
	std::unordered_map<UInt64, CachedLeafTable> sLeafTableCache;
	// GDW-04: Track last frozen frame per FaceGen BufferData so unfrozen->frozen transitions re-upload freshly morphed vertices.
	std::unordered_map<const NiGeometryBufferData*, UInt32> sFrozenFaceGenLastFrame;
	UInt32                       sLeafVertCursor = 0u;
	UInt32                       sLeafIdxCursor = 0u;
	UInt32                       sLeafDataCursor = 0u;
	std::vector<GpuLeafInstance> sLeafInstances;
	std::vector<DrawIndexedIndirectCmd> sLeafIndirectCmds;
	std::vector<GpuLeafVertex>   sTmpLeafVerts;
	std::vector<UInt32>          sTmpLeafIndices;

	inline void RecordUnclaimed(UInt16 passId, const UInt8* pass) {
		UInt32 propVt = 0u, shaderVt = 0u;
		const char* name = nullptr;
		if (pass) {
			const NiGeometry* g = *(const NiGeometry* const*)pass;
			if (g && (uintptr_t)g > 0x10000u) {
				const UInt8* prop = (const UInt8*)g->propertyState.m_spShadeProperty;
				if (prop && (uintptr_t)prop > 0x10000u) propVt = *(const UInt32*)prop;
				if (g->shader && (uintptr_t)g->shader > 0x10000u) shaderVt = *(const UInt32*)g->shader;
				name = g->m_pcName;
			}
		}
		for (UInt32 i = 0u; i < sUnclaimedN; i++) {
			if (sUnclaimed[i].passId == passId && sUnclaimed[i].propVt == propVt && sUnclaimed[i].shaderVt == shaderVt) {
				sUnclaimed[i].count++;
				return;
			}
		}
		if (sUnclaimedN < kMaxUnclaimedSlots) {
			UnclaimedPassStat& u = sUnclaimed[sUnclaimedN++];
			u.passId = passId;
			u.propVt = propVt;
			u.shaderVt = shaderVt;
			u.count = 1u;
			if (name && name[0]) strncpy_s(u.sampleName, sizeof(u.sampleName), name, _TRUNCATE);
			else strcpy_s(u.sampleName, sizeof(u.sampleName), "?");
		}
	}

	inline bool UploadLeafMesh(ID3D9NvrExt* ext, const NiGeometryBufferData* bd, CachedLeafMesh& out) {
		out = {};
		if (!ext || !sLeafVertBuf || !sLeafIdxBuf || !bd || !bd->VertexDeclaration || bd->FVF || !bd->IB) return false;
		D3DVERTEXELEMENT9 elems[32];
		UINT eCount = 0u;
		if (FAILED(bd->VertexDeclaration->GetDeclaration(nullptr, &eCount)) || eCount == 0u || eCount > 32u) return false;
		if (FAILED(bd->VertexDeclaration->GetDeclaration(elems, &eCount))) return false;
		struct Elem { int stream = -1; WORD offset = 0; BYTE type = 0; };
		Elem ePos, eNorm, eUv, eBlend;
		for (UINT i = 0u; i < eCount && elems[i].Stream != 0xFF; i++) {
			const D3DVERTEXELEMENT9& e = elems[i];
			if (e.Usage == D3DDECLUSAGE_POSITION && e.UsageIndex == 0 && ePos.stream < 0)
				ePos = { (int)e.Stream, e.Offset, e.Type };
			else if (e.Usage == D3DDECLUSAGE_NORMAL && e.UsageIndex == 0 && eNorm.stream < 0)
				eNorm = { (int)e.Stream, e.Offset, e.Type };
			else if (e.Usage == D3DDECLUSAGE_TEXCOORD && e.UsageIndex == 0 && eUv.stream < 0)
				eUv = { (int)e.Stream, e.Offset, e.Type };
			else if (e.Usage == D3DDECLUSAGE_BLENDINDICES && e.UsageIndex == 0 && eBlend.stream < 0)
				eBlend = { (int)e.Stream, e.Offset, e.Type };
		}
		if (ePos.stream < 0 || eUv.stream < 0 || eBlend.stream < 0) return false;
		if (ePos.type != D3DDECLTYPE_FLOAT3 || eBlend.type != D3DDECLTYPE_FLOAT4) return false;
		if (eUv.type != D3DDECLTYPE_FLOAT2 && eUv.type != D3DDECLTYPE_FLOAT16_2) return false;
		const int strm = ePos.stream;
		if (eUv.stream != strm || eBlend.stream != strm || (eNorm.stream >= 0 && eNorm.stream != strm)) return false;
		if ((UInt32)strm >= bd->StreamCount || !bd->VBChip[strm] || !bd->VBChip[strm]->VB) return false;
		const UInt32 vc = bd->VertCount;
		const UInt32 tc = bd->TriCount;
		if (!vc || !tc || sLeafVertCursor + vc > kMaxLeafVerts || sLeafIdxCursor + tc * 3u > kMaxLeafIndices) return false;

		IDirect3DVertexBuffer9* vb = bd->VBChip[strm]->VB;
		const UInt32 stride = bd->VertexStride[strm];
		D3DVERTEXBUFFER_DESC vd = {};
		D3DINDEXBUFFER_DESC id = {};
		if (FAILED(vb->GetDesc(&vd)) || FAILED(bd->IB->GetDesc(&id))) return false;
		// GDW-01: Never lock or permanently cache dynamic vertex buffers.
		if ((vd.Usage & D3DUSAGE_DYNAMIC) != 0u) return false;
		const UInt32 vOffBytes = bd->BaseVertexIndex * stride;
		if (vOffBytes + vc * stride > vd.Size) return false;

		void* vBits = nullptr;
		if (FAILED(vb->Lock(vOffBytes, vc * stride, &vBits, D3DLOCK_READONLY)) || !vBits) return false;
		sTmpLeafVerts.resize(vc);
		auto halfToF = [](UInt16 h) -> float {
			const UInt32 sign = (h & 0x8000u) << 16u;
			UInt32 exp = (h >> 10u) & 0x1Fu;
			UInt32 man = h & 0x3FFu;
			UInt32 bits = 0u;
			if (exp == 0u) {
				if (man != 0u) {
					exp = 127u - 15u + 1u;
					while (!(man & 0x400u)) { man <<= 1u; exp--; }
					man &= 0x3FFu;
					bits = sign | (exp << 23u) | (man << 13u);
				} else bits = sign;
			} else if (exp == 31u) {
				bits = sign | 0x7F800000u | (man << 13u);
			} else {
				bits = sign | ((exp + 127u - 15u) << 23u) | (man << 13u);
			}
			float f; std::memcpy(&f, &bits, 4); return f;
		};
		const UInt8* base = (const UInt8*)vBits;
		for (UInt32 i = 0u; i < vc; i++) {
			const UInt8* v = base + (size_t)i * stride;
			GpuLeafVertex& lv = sTmpLeafVerts[i];
			std::memcpy(&lv.px, v + ePos.offset, 12u);
			if (eUv.type == D3DDECLTYPE_FLOAT16_2) {
				const UInt16* hu = (const UInt16*)(v + eUv.offset);
				lv.u = halfToF(hu[0]);
				lv.v = halfToF(hu[1]);
			} else {
				std::memcpy(&lv.u, v + eUv.offset, 8u);
			}
			if (eNorm.stream >= 0 && eNorm.type == D3DDECLTYPE_FLOAT3) {
				std::memcpy(&lv.nx, v + eNorm.offset, 12u);
			} else {
				lv.nx = 0.0f; lv.ny = 0.0f; lv.nz = 1.0f;
			}
			std::memcpy(&lv.bx, v + eBlend.offset, 16u);
		}
		vb->Unlock();

		const bool idx32 = (id.Format == D3DFMT_INDEX32);
		const UInt32 idxStride = idx32 ? 4u : 2u;
		const UInt32 totalIb = id.Size / idxStride;
		void* iBits = nullptr;
		if (FAILED(bd->IB->Lock(0u, 0u, &iBits, D3DLOCK_READONLY)) || !iBits) return false;
		sTmpLeafIndices.clear();
		sTmpLeafIndices.reserve((size_t)tc * 3u);
		auto readIdx = [&](UInt32 k) -> UInt32 {
			return idx32 ? ((const UInt32*)iBits)[k] : (UInt32)((const UInt16*)iBits)[k];
		};
		const bool isStrip = (bd->NumArrays > 0u && bd->TriCount > 0u && bd->IB && bd->ArrayLengths && bd->ArrayLengths[0] > 0u);
		if (isStrip) {
			UInt32 cursor = 0u;
			for (UInt32 a = 0u; a < bd->NumArrays; a++) {
				const UInt32 len = bd->ArrayLengths[a];
				if (len < 3u || cursor + len > totalIb) { cursor += len; continue; }
				for (UInt32 t = 0u; t + 2u < len; t++) {
					UInt32 i0 = readIdx(cursor + t);
					UInt32 i1 = readIdx(cursor + t + 1u);
					UInt32 i2 = readIdx(cursor + t + 2u);
					if (t & 1u) std::swap(i1, i2);
					if (i0 >= vc || i1 >= vc || i2 >= vc || i0 == i1 || i1 == i2 || i0 == i2) continue;
					sTmpLeafIndices.push_back(i0);
					sTmpLeafIndices.push_back(i1);
					sTmpLeafIndices.push_back(i2);
				}
				cursor += len;
			}
		} else {
			const UInt32 need = tc * 3u;
			if (need <= totalIb) {
				for (UInt32 k = 0u; k < need; k++) {
					const UInt32 idx = readIdx(k);
					sTmpLeafIndices.push_back(idx < vc ? idx : 0u);
				}
			}
		}
		bd->IB->Unlock();

		const UInt32 uploadedIdx = (UInt32)sTmpLeafIndices.size();
		if (uploadedIdx < 3u || sLeafIdxCursor + uploadedIdx > kMaxLeafIndices) return false;
		if (!UploadBufferChunked(ext, sLeafVertBuf, sLeafVertCursor * (UINT)sizeof(GpuLeafVertex),
				sTmpLeafVerts.data(), vc * (UINT)sizeof(GpuLeafVertex)) ||
			!UploadBufferChunked(ext, sLeafIdxBuf, sLeafIdxCursor * (UINT)sizeof(UInt32),
				sTmpLeafIndices.data(), uploadedIdx * (UINT)sizeof(UInt32))) {
			return false;
		}
		out.vertexOffset = sLeafVertCursor;
		out.firstIndex   = sLeafIdxCursor;
		out.indexCount   = uploadedIdx;
		out.bd           = bd;
		out.vertCount    = vc;
		sLeafVertCursor += vc;
		sLeafIdxCursor  += uploadedIdx;
		return true;
	}

	inline bool UploadLeafTable(ID3D9NvrExt* ext, const float* leafBase, UInt32& outOffset, UInt32& outCount) {
		outOffset = 0u; outCount = 0u;
		if (!ext || !sLeafDataBuf || !leafBase) return false;
		constexpr UInt32 kRows = 48u;
		// GDW-01: Hash the 48 vec4s (768 bytes) by content rather than keying on raw leafBase pointer identity.
		UInt64 h = 14695981039346656037ull;
		const UInt32* words = reinterpret_cast<const UInt32*>(leafBase);
		for (UInt32 i = 0u; i < kRows * 4u; i++) {
			h ^= (UInt64)words[i];
			h *= 1099511628211ull;
		}
		auto it = sLeafTableCache.find(h);
		if (it != sLeafTableCache.end()) {
			outOffset = it->second.offset;
			outCount  = it->second.count;
			return true;
		}
		if (sLeafDataCursor + kRows > kMaxLeafDataVec4) return false;
		if (!UploadBufferChunked(ext, sLeafDataBuf, sLeafDataCursor * 16u, leafBase, kRows * 16u))
			return false;
		CachedLeafTable t;
		t.offset = sLeafDataCursor;
		t.count  = kRows;
		t.hash   = h;
		sLeafDataCursor += kRows;
		sLeafTableCache[h] = t;
		outOffset = t.offset;
		outCount  = t.count;
		return true;
	}
	UInt32                       sTexRegCalls   = 0;
	UInt32                       sTexCacheHits  = 0;
	double                       sQpcInvMs      = 0.0;
	double                       sBeginMsSum    = 0.0;
	double                       sRenderMsSum   = 0.0;

	// Per-frame sun + point-cube shadow state (disjoint slices across passes)
	UInt32                       sShadowInstCursor   = 0;
	UInt32                       sShadowBoneCursor   = 0;
	UInt32                       sShadowIndCursor    = 0;
	UInt32                       sShadowBudgetMeshes = 0;
	UInt32                       sShadowBudgetBytes  = 0;
	std::vector<GpuShadowInstance> sShadowInstScratch;
	std::vector<float>           sShadowBoneScratch;
	std::vector<DrawIndexedIndirectCmd> sShadowIndBuckets[4];
	std::vector<DrawIndexedIndirectCmd> sShadowIndPackScratch;
	std::vector<NiGeometry*>     sShadowKeepScratch;
	std::vector<NiGeometry*>     sShadowOrigScratch[3];
	struct CachedShadowSkin {
		UInt32            partCount = 0u;
		const CachedMesh* meshes[16] = {};
		UInt32            partBoneBase[16] = {};
	};
	FlatGenPtrMap<NiSkinInstance, CachedShadowSkin, 2048u>         sFrameShadowSkinCache;
	FlatGenPtrMap<NiGeometryBufferData, const CachedMesh*, 16384u> sFrameShadowRigidCache;
	FlatGenPtrMap<NiSourceTexture, UInt8, 1024u>                   sFramePlantClassCache;
	// Phase 4: per-frame cache of prepared skinned bone matrices shared between sun shadows and main world pass.
	struct CachedBuiltSkin {
		double cam[3] = {};
		UInt32 boneOffset = 0u;
		UInt32 bones = 0u;
		UInt32 partCount = 0u;
		UInt32 totalBones = 0u;
		const NiSkinPartition::Partition* parts[16] = {};
		float  bmin[16][3] = {};
		float  bmax[16][3] = {};
		bool   hasBounds = false;
	};
	FlatGenPtrMap<NiSkinInstance, CachedBuiltSkin, 2048u>          sFrameBuiltSkinCache;
	std::vector<float>                                             sFrameBuiltSkinBones;
	UInt32                                                         sFrameBuiltSkinFrame = ~0u;
	// Phase 4: universal 8192-slot direct-mapped front cache in front of sMeshCache for rigid + skinned partition lookups.
	struct MeshFrontSlot {
		const NiGeometryBufferData* data;
		const void* vb0;
		const void* ib;
		const CachedMesh* mesh;
		UInt32 vertCount;
		UInt32 triCount;
		UInt32 baseVertexIndex;
		UInt32 maxBones;
		UInt32 gen;
		UInt8  isSkinned;
		UInt8  bpv;
	};
	MeshFrontSlot                                                  sMeshFrontCache[8192] = {};
	UInt32                                                         sMeshFrontGen = 1u;
	inline void InvalidateMeshFrontCache() {
		if (++sMeshFrontGen == 0u) {
			std::memset(sMeshFrontCache, 0, sizeof(sMeshFrontCache));
			sMeshFrontGen = 1u;
		}
	}
	std::vector<std::pair<const NiSkinInstance*, CachedShadowSkin>> sPendingShadowSkins;
	UInt32                       sShadowClaimed      = 0;
	UInt32                       sShadowSkinned      = 0;
	UInt32                       sShadowFallback     = 0;
	UInt32                       sShadowCascades     = 0;
	float                        sShadowMs           = 0.0f;
	double                       sShadowMsSum        = 0.0;
	UInt32                       sCubeClaimed        = 0;
	UInt32                       sCubeSkinned        = 0;
	UInt32                       sCubeFallback       = 0;
	UInt32                       sCubeFaces          = 0;
	float                        sCubeMs             = 0.0f;
	double                       sCubeMsSum          = 0.0;

	// GPU-driven vanilla grass card state
	struct CachedGrassPatch {
		const NiGeometryData*       geomData = nullptr;
		const NiGeometryBufferData* buffData = nullptr;
		UInt32                      vertCount = 0;
		UInt32                      firstIndex = 0;
		UInt32                      indexCount = 0;
		UInt32                      vertexOffset = 0;
		UInt32                      lod1FirstIndex = 0;
		UInt32                      lod1IndexCount = 0;
		UInt32                      lod1VertexOffset = 0;
		UInt32                      lod2FirstIndex = 0;
		UInt32                      lod2IndexCount = 0;
		UInt32                      lod2VertexOffset = 0;
		UInt32                      tuftOffset = 0;
		UInt32                      tuftCount  = 0;
		UInt32                      allocTuftCount = 0;
		UInt64                      tuftHash   = 0ull;
		float                       scaleMask[3] = {};
		float                       tuftBoundRadius = 0.0f;
		float                       patchRadius = 0.0f;
		float                       bminZ = 0.0f;
		float                       heightSpan = 32.0f;
		float                       alphaRef = 0.4f;
		float                       center[3] = {};
		UInt8                       variant = 0;
		UInt8                       smpIdx  = 3u; // (clampU ? 1 : 0) | (clampV ? 2 : 0); FNV TallGrassShader defaults to CLAMP
		bool                        isStatic = false;
		bool                        twoSided = false;
		bool                        hasVColor = false;
		NiSourceTexture*            diffuseTex = nullptr;
		IDirect3DTexture9*          normalTex  = nullptr;
		CachedMesh*                 templateMesh = nullptr;
		UInt32                      templateMeshEpoch = 0u;
		UInt32                      vertsPerTuft = 0u;
		UInt32                      rawAlphaRef = 128u;
		bool                        hasCpuTufts = false;
		UINT                        cachedDiffSlot = 0u;
		UINT                        cachedNormSlot = 0u;
		UInt32                      cachedTexEpoch = 0u;
		float                       cachedCovRef = -1.0f;
		bool                        cachedNormEnabled = false;
		UInt32                      lastSeenFrame = 0u;
		UInt64                      firstSeenMs = 0ull;
	};
	FlatPtrSet                   sClaimedGrassPasses;
	std::unordered_map<const NiGeometry*, CachedGrassPatch> sGrassPatchCache;
	std::vector<NiPoint4>        sGrassTuftCpu;
	std::unordered_map<const IDirect3DBaseTexture9*, UINT>  sGrassNormalTexSlots;
	std::unordered_map<IDirect3DBaseTexture9*, UINT>        sSourceTexSlots;
	struct AlphaMipCacheEntry {
		IDirect3DTexture9* tex = nullptr;
		bool attempted = false;
	};
	struct AlphaMipFastEntry {
		std::string        rawPath;
		IDirect3DTexture9* tex = nullptr; // non-owning; owned by sAlphaMipByKey
	};
	constexpr size_t kMaxAlphaMipCache = 256u;
	std::unordered_map<std::string, AlphaMipCacheEntry>     sAlphaMipByKey;
	std::unordered_map<uint64_t, AlphaMipFastEntry>         sAlphaMipFastCache;
	UInt32                                                  sAlphaMipRebuiltCount = 0u;
	UInt32                                                  sAlphaMipLoggedCount  = 0u;
	struct GrassBatchLodGeom {
		UInt32 lod1FirstIndex = 0;
		UInt32 lod1IndexCount = 0;
		UInt32 lod1VertexOffset = 0;
		UInt32 lod2FirstIndex = 0;
		UInt32 lod2IndexCount = 0;
		UInt32 lod2VertexOffset = 0;
	};
	std::vector<GpuGrassBatch>   sGrassBatches;
	std::vector<GpuGrassBatch>   sLastUploadedGrassBatches;
	std::vector<GrassBatchLodGeom> sGrassBatchLods;
	std::vector<float>           sGrassBatchDistSq;
	std::vector<DrawIndexedIndirectCmd> sGrassInitCmds;           // kGrassRingCount * batchCount (front-to-back rings)
	std::vector<DrawIndexedIndirectCmd> sGrassShadowInitCmds;     // batchCount (mid/far cascades: LOD2 -> LOD1 -> LOD0)
	std::vector<DrawIndexedIndirectCmd> sGrassShadowNearInitCmds; // batchCount (near cascade 0: LOD1 -> LOD0)
	std::vector<UInt32>          sGrassChunks;                    // GDW-10: flat 1D (batchIdx, tuftOffset) pairs
	std::vector<UInt32>          sLastUploadedGrassChunks;
	UInt32                       sGrassChunkCount        = 0u;
	UInt64                       sLastGrassEmaMs         = 0ull;
	UInt32                       sBindlessTexEpoch       = 1u;
	UInt32                       sGrassMeshEpoch         = 1u;
	UInt32                       sGrassBufEpoch          = 0u;
	UInt32                       sGrassUploadSkips       = 0u;
	UInt32                       sGrassBackBatches       = 0;
	UInt32                       sGrassTwoBatches        = 0;
	bool                         sGrassActive            = false;
	bool                         sGrassAllClaimed        = false;
	bool                         sGrassUploadedThisFrame = false;
	float                        sGrassFadeStart         = 0.0f;
	float                        sGrassFadeRange         = 0.0f;
	GameSetting*                 sIniGrassStart          = nullptr;
	GameSetting*                 sIniGrassRange          = nullptr;
	float                        sGrassAddlX             = 1.0f;
	UInt32                       sGrassTuftCursor        = 0;
	GrassSpanAllocator           sGrassTuftAlloc;
	UInt32                       sAlphaMipRebuiltThisFrame = 0;
	constexpr UInt32             kMaxAlphaMipRebuildsPerFrame = 2u;
	UInt32                       sGrassMaxBatchTufts     = 0;
	UInt32                       sGrassClaimed           = 0;
	UInt32                       sGrassTufts             = 0;
	UInt32                       sGrassFallback          = 0;
	float                        sSmoothedGrassTufts     = 0.0f;
	float                        sSmoothedGrassAvgTris   = 0.0f;
	GrassCardLod::ThinLodParams  sLastGrassThinLod       = {};
	float                        sGrassMs                = 0.0f;
	double                       sGrassMsSum             = 0.0;
	UInt32                       sFramesSinceReset       = 0;
	bool                         sGeomPoolHitFull        = false;
	bool                         sBindlessHitFull        = false;

	bool UploadBufferChunked(ID3D9NvrExt* ext, ID3D9NvrExtBuffer* buf, UINT offset, const void* data, UINT bytes) {
		if (!ext || !buf || (!data && bytes)) return false;
		if (bytes == 0u) return true;
		const UInt8* src = (const UInt8*)data;
		// Only advance pos after chunk succeeds, so fallback resumes safely from failed offset.
		UINT pos = 0;
		if (sAsset2 && bytes > 4096u) {
			constexpr UINT kBulkChunkBytes = 2u * 1024u * 1024u;
			bool bulkOk = true;
			while (pos < bytes) {
				const UINT chunk = (std::min)(bytes - pos, kBulkChunkBytes);
				if (FAILED(sAsset2->UploadBufferBulk(buf, offset + pos, chunk, src + pos))) {
					bulkOk = false;
					break;
				}
				pos += chunk;
			}
			if (bulkOk) return true;
		}
		while (pos < bytes) {
			const UINT chunk = (std::min)(bytes - pos, kUploadChunkBytes);
			if (FAILED(ext->UpdateBuffer(buf, offset + pos, chunk, src + pos)))
				return false;
			pos += chunk;
		}
		return true;
	}

	bool CreateSpirvComputePipeline(const char* name, const NVR_EXT_BINDING_DESC* bindings, UINT bindingCount, UINT pushSize, ID3D9NvrExtPipeline** out) {
		std::vector<char> words;
		if (!DxvkCompute::LoadSpirv(name, words)) return false;
		NVR_EXT_COMPUTE_PIPELINE_DESC desc = {};
		desc.pSpirv           = words.data();
		desc.SpirvSize        = (UINT)words.size();
		desc.BindingCount     = bindingCount;
		desc.pBindings        = bindings;
		desc.PushConstantSize = pushSize;
		desc.UsesSamplerHeap  = FALSE;
		desc.pDebugName       = name;
		return SUCCEEDED(DxvkCompute::Extension()->CreateComputePipeline(&desc, out));
	}

	UInt64 HashGrassTufts(const NiPoint4* data, UInt32 count) {
		UInt64 h = 14695981039346656037ull ^ ((UInt64)count * 0x9E3779B97F4A7C15ull);
		const UInt64* words = reinterpret_cast<const UInt64*>(data);
		const UInt32 nWords = count * 2u;
		for (UInt32 i = 0u; i < nWords; i++) {
			h ^= words[i];
			h *= 1099511628211ull;
		}
		return h;
	}

	void ComputeGrassPatchBounds(const NiPoint4* data, UInt32 count, float tuftRadius, float outCenter[3], float& outRadius) {
		double cx = 0.0, cy = 0.0, cz = 0.0;
		UInt32 valid = 0u;
		for (UInt32 ti = 0u; ti < count; ti++) {
			const NiPoint4& t = data[ti];
			// Skip FNV's dead/removed slot sentinel (0, 0, -10, 0) if present
			if (t.x == 0.0f && t.y == 0.0f && t.z == -10.0f && t.w == 0.0f) continue;
			cx += (double)t.x;
			cy += (double)t.y;
			cz += (double)t.z;
			valid++;
		}
		if (valid == 0u) {
			outCenter[0] = outCenter[1] = outCenter[2] = 0.0f;
			outRadius = tuftRadius;
			return;
		}
		const double invT = 1.0 / (double)valid;
		outCenter[0] = (float)(cx * invT);
		outCenter[1] = (float)(cy * invT);
		outCenter[2] = (float)(cz * invT);
		float maxDistSq = 0.0f;
		for (UInt32 ti = 0u; ti < count; ti++) {
			const NiPoint4& t = data[ti];
			if (t.x == 0.0f && t.y == 0.0f && t.z == -10.0f && t.w == 0.0f) continue;
			const float dx = t.x - outCenter[0];
			const float dy = t.y - outCenter[1];
			const float dz = t.z - outCenter[2];
			const float d2 = dx * dx + dy * dy + dz * dz;
			if (d2 > maxDistSq) maxDistSq = d2;
		}
		outRadius = sqrtf(maxDistSq) + tuftRadius;
	}

	void ResetGrassTuftPool() {
		Logger::Log("UNOFFICIAL GpuDrivenWorld: ResetGrassTuftPool (used=%u cursor=%u/%u patches=%u)",
			sGrassTuftAlloc.used, sGrassTuftCursor, kMaxGrassTufts, (unsigned)sGrassPatchCache.size());
		sGrassPatchCache.clear();
		sLastUploadedGrassBatches.clear();
		sGrassBufEpoch = 0u;
		sGrassTuftCpu.clear();
		sGrassTuftCpu.shrink_to_fit();
		sGrassTuftCursor = 0u;
		sGrassTuftAlloc.Reset(kMaxGrassTufts);
		UInt32 retiredGrass = 0u;
		for (auto it = sMeshCache.begin(); it != sMeshCache.end(); ) {
			if (it->first.isSkinned == 2u || it->first.isSkinned == 3u) {
				const CachedMesh& m = it->second;
				const UInt32 allocIdx = m.allocIndexCount ? m.allocIndexCount : m.indexCount;
				if (allocIdx > 0u && m.vertCount > 0u) {
					sRetiredMeshSpans.push_back({ m.vertexOffset, m.vertCount, m.firstIndex, allocIdx, sInnerFrameSeq + 6u });
					sRetiredVerts += m.vertCount;
					sRetiredIndices += allocIdx;
				}
				it = sMeshCache.erase(it);
				retiredGrass++;
			} else {
				++it;
			}
		}
		if (retiredGrass > 0u) {
			sGrassMeshEpoch++;
			sMeshPoolEpoch++;
			InvalidateMeshFrontCache();
			Stats.cachedMeshes = (unsigned)sMeshCache.size();
		}
	}

	void QueueRetireBindlessSlot(UINT slot) {
		if (slot == 0u) return;
		sRetiredBindlessSlots.push_back({ slot, sInnerFrameSeq + 6u });
	}

	void DrainRetiredBindlessSlots() {
		for (size_t i = 0; i < sRetiredBindlessSlots.size(); ) {
			if ((SInt32)(sInnerFrameSeq - sRetiredBindlessSlots[i].readyFrame) >= 0) {
				if (sAssetExt) sAssetExt->UnregisterBindlessSlot(sRetiredBindlessSlots[i].slot);
				sRetiredBindlessSlots[i] = sRetiredBindlessSlots.back();
				sRetiredBindlessSlots.pop_back();
			} else {
				i++;
			}
		}
		for (size_t i = 0; i < sRetiredAlphaMipTexes.size(); ) {
			if ((SInt32)(sInnerFrameSeq - sRetiredAlphaMipTexes[i].readyFrame) >= 0) {
				if (sRetiredAlphaMipTexes[i].tex) sRetiredAlphaMipTexes[i].tex->Release();
				sRetiredAlphaMipTexes[i] = sRetiredAlphaMipTexes.back();
				sRetiredAlphaMipTexes.pop_back();
			} else {
				i++;
			}
		}
	}

	void DrainRetiredInnerSpans() {
		for (size_t i = 0; i < sRetiredMeshSpans.size(); ) {
			if ((SInt32)(sInnerFrameSeq - sRetiredMeshSpans[i].readyFrame) >= 0) {
				sVertAlloc.Free(sRetiredMeshSpans[i].vOff, sRetiredMeshSpans[i].vCnt);
				sIdxAlloc.Free(sRetiredMeshSpans[i].iOff, sRetiredMeshSpans[i].iCnt);
				sRetiredVerts = (sRetiredVerts >= sRetiredMeshSpans[i].vCnt) ? (sRetiredVerts - sRetiredMeshSpans[i].vCnt) : 0u;
				sRetiredIndices = (sRetiredIndices >= sRetiredMeshSpans[i].iCnt) ? (sRetiredIndices - sRetiredMeshSpans[i].iCnt) : 0u;
				sRetiredMeshSpans[i] = sRetiredMeshSpans.back();
				sRetiredMeshSpans.pop_back();
			} else {
				i++;
			}
		}
	}

	UInt32 EvictStaleInnerMeshes(UInt32 minAgeFrames, UInt32 targetFreeVerts, UInt32 targetFreeIdx, bool useMainAge = false) {
		struct Cand { MeshKey key; UInt32 lastUsed; UInt32 vOff; UInt32 vCnt; UInt32 iOff; UInt32 iCnt; };
		std::vector<Cand> cands;
		cands.reserve(sMeshCache.size());
		bool erasedFailed = false;
		for (auto it = sMeshCache.begin(); it != sMeshCache.end(); ) {
			const CachedMesh& m = it->second;
			const UInt32 ageRef = useMainAge ? m.lastMainFrame : m.lastUsedFrame;
			if (m.indexCount == 0u || m.vertCount == 0u) {
				if ((UInt32)(sInnerFrameSeq - ageRef) >= minAgeFrames) {
					it = sMeshCache.erase(it);
					erasedFailed = true;
					continue;
				}
				++it;
				continue;
			}
			const bool isGrassTemplate = (it->first.isSkinned == 2u || it->first.isSkinned == 3u);
			if (!m.pinned && !(isGrassTemplate && !sGrassPatchCache.empty()) &&
				!Ring0World::UsesBufferData(it->first.data) && (UInt32)(sInnerFrameSeq - ageRef) >= minAgeFrames)
				cands.push_back({ it->first, ageRef, m.vertexOffset, m.vertCount, m.firstIndex, m.allocIndexCount ? m.allocIndexCount : m.indexCount });
			++it;
		}
		if (cands.empty()) {
			Stats.cachedMeshes = (unsigned)sMeshCache.size();
			return 0u;
		}
		std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) {
			return (SInt32)(a.lastUsed - b.lastUsed) < 0;
		});
		UInt32 freedV = 0u, freedI = 0u, evicted = 0u;
		bool evictedGrass = false;
		for (const Cand& c : cands) {
			if (freedV >= targetFreeVerts && freedI >= targetFreeIdx) break;
			if (c.key.isSkinned == 2u || c.key.isSkinned == 3u) evictedGrass = true;
			sMeshCache.erase(c.key);
			sRetiredMeshSpans.push_back({ c.vOff, c.vCnt, c.iOff, c.iCnt, sInnerFrameSeq + 6u });
			sRetiredVerts += c.vCnt;
			sRetiredIndices += c.iCnt;
			freedV += c.vCnt;
			freedI += c.iCnt;
			evicted++;
		}
		Stats.cachedMeshes = (unsigned)sMeshCache.size();
		if (evicted > 0u || erasedFailed) {
			InvalidateMeshFrontCache();
		}
		if (evicted > 0u) {
			sMeshPoolEpoch++;
			if (evictedGrass) sGrassMeshEpoch++;
			sFrameShadowSkinCache.Clear();
			sFrameShadowRigidCache.Clear();
			sFrameBuiltSkinCache.Clear();
			sFrameBuiltSkinBones.clear();
			static uint32_t sEvictLogs = 0;
			if (sEvictLogs < 16u) {
				sEvictLogs++;
				Logger::Log("UNOFFICIAL GpuDrivenWorld: LRU evicted %u stale inner meshes (age>=%u%s, freed=%uv/%ui, used=%u/%uv %u/%ui)",
					evicted, minAgeFrames, useMainAge ? " main" : "", freedV, freedI, sVertAlloc.used, kMaxVertices, sIdxAlloc.used, kMaxIndices);
			}
		}
		// GDW-01: Recycle leaf pools when >75% full so SpeedTree leaves never permanently fall back to D3D9.
		if (sLeafVertCursor > (kMaxLeafVerts * 3u) / 4u ||
			sLeafIdxCursor > (kMaxLeafIndices * 3u) / 4u ||
			sLeafDataCursor > (kMaxLeafDataVec4 * 3u) / 4u) {
			sLeafMeshCache.clear();
			sLeafTableCache.clear();
			sLeafVertCursor = 0u;
			sLeafIdxCursor = 0u;
			sLeafDataCursor = 0u;
		}
		return evicted;
	}

	void ResetGeometryPoolOnly() {
		Logger::Log("UNOFFICIAL GpuDrivenWorld: ResetGeometryPoolOnly (verts=%u/%u idx=%u/%u tex=%u meshes=%u tufts=%u)",
			sVertAlloc.used, kMaxVertices, sIdxAlloc.used, kMaxIndices, sTextureSlots, (unsigned)sMeshCache.size(), sGrassTuftCursor);
		sMeshCache.clear();
		InvalidateMeshFrontCache();
		sPendingPayload = {};
		sFrameShadowSkinCache.Clear();
		sFrameShadowRigidCache.Clear();
		sFrameBuiltSkinCache.Clear();
		sFrameBuiltSkinBones.clear();
		sFramePlantClassCache.Clear();
		sPendingShadowSkins.clear();
		sGrassPatchCache.clear();
		sLastUploadedGrassBatches.clear();
		sLastUploadedGrassChunks.clear();
		sGrassBufEpoch = 0u;
		sBindlessTexEpoch++;
		sLeafMeshCache.clear();
		sLeafTableCache.clear();
		sFrozenFaceGenLastFrame.clear();
		sLeafVertCursor = 0u;
		sLeafIdxCursor = 0u;
		sLeafDataCursor = 0u;
		sLeafActive = false;
		Ring0World::InvalidateAll();
		sRing0Active = false;
		sRing0TickedThisFrame = false;
		sRing0AccumSkipped = 0u;
		sGrassTuftCpu.clear();
		sGrassTuftCpu.shrink_to_fit();
		sMotionHist.Clear();
		sMotionPrevValid = false;
		sPrevBones.clear();
		sGeoClaimCache.clear();
		sMeshPoolEpoch++;
		sGrassMeshEpoch++;
		sVertAlloc.Reset(kMaxVertices);
		sIdxAlloc.Reset(kMaxIndices);
		sRetiredMeshSpans.clear();
		sRetiredVerts = 0u;
		sRetiredIndices = 0u;
		sGrassTuftCursor = 0;
		sGrassTuftAlloc.Reset(kMaxGrassTufts);
		sFramesSinceReset = 0;
		sGeomPoolHitFull = false;
		if (sTmpVerts.capacity() > 262144u) std::vector<GpuWorldVertex>().swap(sTmpVerts);
		if (sTmpIndices.capacity() > 524288u) std::vector<UInt32>().swap(sTmpIndices);
	}

	void ResetPools(bool clearAlphaMips = false) {
		Logger::Log("UNOFFICIAL GpuDrivenWorld: ResetPools (verts=%u/%u idx=%u/%u tex=%u meshes=%u tufts=%u alphaMips=%u%s)",
			sVertAlloc.used, kMaxVertices, sIdxAlloc.used, kMaxIndices, sTextureSlots, (unsigned)sMeshCache.size(), sGrassTuftCursor,
			(unsigned)sAlphaMipByKey.size(), clearAlphaMips ? " [clearing]" : "");
		sMeshCache.clear();
		InvalidateMeshFrontCache();
		sPendingPayload = {};
		sFrameShadowSkinCache.Clear();
		sFrameShadowRigidCache.Clear();
		sFrameBuiltSkinCache.Clear();
		sFrameBuiltSkinBones.clear();
		sFramePlantClassCache.Clear();
		sPendingShadowSkins.clear();
		sGrassPatchCache.clear();
		sLastUploadedGrassBatches.clear();
		sLastUploadedGrassChunks.clear();
		sGrassBufEpoch = 0u;
		sBindlessTexEpoch++;
		sLeafMeshCache.clear();
		sLeafTableCache.clear();
		sFrozenFaceGenLastFrame.clear();
		sLeafVertCursor = 0u;
		sLeafIdxCursor = 0u;
		sLeafDataCursor = 0u;
		sLeafActive = false;
		Ring0World::InvalidateAll();
		sRing0Active = false;
		sRing0TickedThisFrame = false;
		sRing0AccumSkipped = 0u;
		sGrassTuftCpu.clear();
		sGrassTuftCpu.shrink_to_fit();
		sGrassNormalTexSlots.clear();
		sSourceTexSlots.clear();
		sSteadyTexSlots.clear();
		sFrameTexCache.Clear();
		sFrameRawTexCache.Clear();
		sMotionHist.Clear();
		sMotionPrevValid = false;
		sPrevBones.clear();
		sGeoClaimCache.clear();
		sMeshPoolEpoch++;
		sGrassMeshEpoch++;
		sVertAlloc.Reset(kMaxVertices);
		sIdxAlloc.Reset(kMaxIndices);
		sRetiredMeshSpans.clear();
		sRetiredBindlessSlots.clear();
		sRetiredVerts = 0u;
		sRetiredIndices = 0u;
		sGrassTuftCursor = 0;
		sGrassTuftAlloc.Reset(kMaxGrassTufts);
		sSmoothedGrassTufts = 0.0f;
		sSmoothedGrassAvgTris = 0.0f;
		sLastGrassThinLod = {};
		sTextureSlots = 0;
		sFramesSinceReset = 0;
		sOuterTickedThisFrame = false;
		sGeomPoolHitFull = false;
		sBindlessHitFull = false;
		InitMatDefault(sOuterMatDescs, sOuterMatMap);
		sOuterMatDirty = true;
		if (sBindless) sBindless->ResetTextures();
		sCubeTexSlots.clear();
		sCubeSlotCount = 0u;
		if (clearAlphaMips && !sAlphaMipByKey.empty()) {
			for (auto& kv : sAlphaMipByKey) {
				if (kv.second.tex) {
					sRetiredAlphaMipTexes.push_back({ kv.second.tex, sInnerFrameSeq + 10u });
					kv.second.tex = nullptr;
				}
			}
			sAlphaMipByKey.clear();
			sAlphaMipFastCache.clear();
			sAlphaMipRebuiltCount = 0u;
		}
		const bool isInteriorNow = (Player && Player->parentCell)
			? Player->parentCell->IsInterior()
			: (TheShaderManager && !TheShaderManager->GameState.isExterior);
		OuterRingLod::OnBindlessReset(isInteriorNow);
	}

	bool IsMaterialDebugViewActive() {
		const PBRShaders* pbr = TheShaderManager ? TheShaderManager->Shaders.PBR : nullptr;
		return pbr && (pbr->MaterialRulesSettings.DebugView || pbr->RmaosSettings.DebugView != 0);
	}

	void RefreshSettings() {
		if (!TheSettingManager) return;
		const UInt32 rev = TheSettingManager->SettingsRevision;
		if (rev == sSettingsRev) return;
		sSettingsRev = rev;

		const bool prevWanted = sWanted;
		SettingManager::Configuration::ConfigNode node;
		sWanted = TheSettingManager->Config.FillNode(&node, "Main.Main.Performance", "GpuDrivenWorld") && node.BoolValue;
		sRing0Wanted = !TheSettingManager->Config.FillNode(&node, "Main.Main.Performance", "GpuDrivenWorldRing0") || node.BoolValue;
		sRing0BypassWanted = !TheSettingManager->Config.FillNode(&node, "Main.Main.Performance", "GpuDrivenWorldRing0Bypass") || node.BoolValue;
		sTwoPass = !TheSettingManager->Config.FillNode(&node, "Main.Main.Performance", "GpuDrivenWorldTwoPass") || node.BoolValue;
		sDebugMode = TheSettingManager->Config.FillNode(&node, "Main.Main.Performance", "GpuDrivenWorldDebug") ? (int)node.IntValue : 0;
		sGpuGrassWanted = TheSettingManager->Config.FillNode(&node, "Shaders.Grass.GPUGrass", "Enabled") && node.BoolValue;
		sTerrainMacroOn = !TheSettingManager->Config.FillNode(&node, "Shaders.Terrain.Macro", "Enabled") || node.BoolValue;
		sTerrainVarOn = TheSettingManager->Config.FillNode(&node, "Shaders.Terrain.Variation", "Enabled") && node.BoolValue;
		sVanillaBridgeOn = !TheSettingManager->Config.FillNode(&node, "Shaders.PBR.Main", "VanillaBridge") || node.BoolValue;
		const float vbRawMax = TheSettingManager->Config.FillNode(&node, "Shaders.PBR.Main", "VanillaBridgeDielectricMax") ? node.FloatValue : 1.0f;
		sVanillaBridgeDielMax = (vbRawMax > 0.0f && vbRawMax < 1.0f) ? (std::max)(vbRawMax, 0.01f) : 1.0f;

		if (sPrevWantedInit && prevWanted != sWanted) {
			if (!sWanted) {
				Active = false;
				sListReady = false;
				sGrassActive = false;
				sGrassAllClaimed = false;
				sLastCell = nullptr;
				sLastWorldSpace = nullptr;
				sLastInterior = false;
				OuterRingLod::OnDisabled();
			} else {
				OuterRingLod::OnReenabled();
				if (sReady) ResetPools();
			}
		}
		sPrevWantedInit = true;
	}

	bool EnsureMidHizCapacity(UINT neededElems) {
		ID3D9NvrExt* ext = DxvkCompute::Extension();
		if (!ext) return false;
		if (sMidHizBuf && neededElems <= sMidHizElems) return true;
		DxvkCompute::Drop(sMidHizBuf);
		const UINT allocElems = (std::max)(neededElems, 262144u); // >= 1 MiB
		NVR_EXT_BUFFER_DESC bd = { allocElems * (UINT)sizeof(float), NVR_EXT_BUFFER_STORAGE, "GpuWorld MidHiz" };
		if (FAILED(ext->CreateBuffer(&bd, &sMidHizBuf))) {
			sMidHizBuf = nullptr;
			sMidHizElems = 0;
			return false;
		}
		sMidHizElems = allocElems;
		return true;
	}

	bool EnsureGrassHizCapacity(UINT neededElems) {
		ID3D9NvrExt* ext = DxvkCompute::Extension();
		if (!ext) return false;
		if (sGrassHizBuf && neededElems <= sGrassHizElems) return true;
		DxvkCompute::Drop(sGrassHizBuf);
		const UINT allocElems = (std::max)(neededElems, 262144u); // >= 1 MiB
		NVR_EXT_BUFFER_DESC bd = { allocElems * (UINT)sizeof(float), NVR_EXT_BUFFER_STORAGE, "GpuWorld GrassHiz" };
		if (FAILED(ext->CreateBuffer(&bd, &sGrassHizBuf))) {
			sGrassHizBuf = nullptr;
			sGrassHizElems = 0;
			return false;
		}
		sGrassHizElems = allocElems;
		return true;
	}

	bool EnsureInitialized() {
		if (sInitAttempted) return sReady;
		sInitAttempted = true;

		ID3D9NvrExt* ext = DxvkCompute::Extension();
		if (!ext) {
			if (!sWarnedUnavail) {
				sWarnedUnavail = true;
				Logger::Log("[WARNING] GpuDrivenWorld requires updated d3d9.dll (1.9-gpuworld): ID3D9NvrExt missing");
			}
			Stats.available = false;
			return false;
		}

		if (FAILED(ext->QueryInterface(__uuidof(ID3D9NvrExtBindless), (void**)&sBindless)) || !sBindless) {
			if (!sWarnedUnavail) {
				sWarnedUnavail = true;
				Logger::Log("[WARNING] GpuDrivenWorld requires updated d3d9.dll (1.9-gpuworld): ID3D9NvrExtBindless unavailable");
			}
			Stats.available = false;
			return false;
		}

		NVR_EXT_BINDLESS_INFO info = {};
		sBindless->GetBindlessInfo(&info);
		if (!info.Supported || !info.HasDrawIndirectFirstInstance || !info.HasDrawIndirectCount) {
			if (!sWarnedUnavail) {
				sWarnedUnavail = true;
				Logger::Log("[WARNING] GpuDrivenWorld requires updated d3d9.dll (1.9-gpuworld): %s", info.Reason[0] ? info.Reason : "unsupported device features");
			}
			DxvkCompute::Drop(sBindless2);
	sBindlessCubeReady = false;
	sCubeTexSlots.clear();
	sCubeSlotCount = 0u;
	DxvkCompute::Drop(sBindless);
			Stats.available = false;
			return false;
		}

		ext->QueryInterface(__uuidof(ID3D9NvrExtReadback), (void**)&sReadback);
		ext->QueryInterface(__uuidof(ID3D9NvrExtAsset), (void**)&sAssetExt);
		ext->QueryInterface(__uuidof(ID3D9NvrExtAsset2), (void**)&sAsset2);
		sBindlessCubeReady = false;
		if (SUCCEEDED(ext->QueryInterface(__uuidof(ID3D9NvrExtBindless2), (void**)&sBindless2)) && sBindless2) {
			UINT maxCubes = 0u;
			sBindless2->GetBindlessCubeInfo(&maxCubes);
			if (maxCubes > 0u) {
				sBindlessCubeReady = true;
				Logger::Log("UNOFFICIAL GpuDrivenWorld: ID3D9NvrExtBindless2 active (maxCubeTextures=%u)", (unsigned)maxCubes);
			}
		}

		auto createBuf = [&](UINT size, UINT flags, const char* dbg, ID3D9NvrExtBuffer** out) -> bool {
			NVR_EXT_BUFFER_DESC bd = { size, flags, dbg };
			return SUCCEEDED(ext->CreateBuffer(&bd, out));
		};

		bool ok = true;
		ok = ok && createBuf(kMaxVertices * sizeof(GpuWorldVertex), NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "GpuWorld VertexBuf", &sVertexBuf);
		ok = ok && createBuf(kMaxIndices * sizeof(UInt32), NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_INDEX | NVR_EXT_BUFFER_TRANSFER_DST, "GpuWorld IndexBuf", &sIndexBuf);
		ok = ok && createBuf(kMaxInstances * sizeof(GpuWorldInstance), NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "GpuWorld InstanceBuf", &sInstanceBuf);
		ok = ok && createBuf(kMaxOuterInstances * sizeof(GpuWorldInstance), NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "GpuWorld OuterInstBuf", &sOuterInstBuf);
		ok = ok && createBuf(kMaxTotalMaterials * sizeof(MaterialResolver::GpuMaterialDesc), NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "GpuWorld MaterialBuf", &sMaterialBuf);
		ok = ok && createBuf(kMaxBones * 12u * sizeof(float), NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "GpuWorld BoneBuf0", &sBoneBufs[0]);
		ok = ok && createBuf(kMaxBones * 12u * sizeof(float), NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "GpuWorld BoneBuf1", &sBoneBufs[1]);
		sBoneRing = 0u;
		sBoneBuf = sBoneBufs[0];
		sPrevBoneBuf = sBoneBufs[1];
		ok = ok && createBuf(sizeof(GpuWorldFrame), NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "GpuWorld FrameBuf", &sFrameBuf);
		ok = ok && createBuf(8u * kMaxInstances * sizeof(DrawIndexedIndirectCmd), NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_INDIRECT | NVR_EXT_BUFFER_TRANSFER_DST, "GpuWorld IndirectBuf", &sIndirectBuf);
		ok = ok && createBuf(kStatsBytes, NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_INDIRECT | NVR_EXT_BUFFER_TRANSFER_SRC | NVR_EXT_BUFFER_TRANSFER_DST, "GpuWorld CountBuf", &sCountBuf);
		ok = ok && createBuf(sizeof(GpuWorldFrame), NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "GpuWorld OuterFrameBuf", &sOuterFrameBuf);
		ok = ok && createBuf(8u * kMaxInstances * sizeof(DrawIndexedIndirectCmd), NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_INDIRECT | NVR_EXT_BUFFER_TRANSFER_DST, "GpuWorld OuterIndirectBuf", &sOuterIndirectBuf);
		ok = ok && createBuf(kStatsBytes, NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_INDIRECT | NVR_EXT_BUFFER_TRANSFER_DST, "GpuWorld OuterCountBuf", &sOuterCountBuf);
		ok = ok && createBuf(kMaxInstances * sizeof(UInt32), NVR_EXT_BUFFER_STORAGE, "GpuWorld RejectedBuf", &sRejectedBuf);
		sRing0Ready = false;
		sRing0ShadowReady = false;
		if (ok) {
			const bool r0Ok =
				createBuf(Ring0World::kMaxRing0Instances * (UINT)sizeof(GpuWorldInstance), NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "GpuWorld Ring0InstBuf", &sRing0InstBuf) &&
				createBuf((UINT)sizeof(GpuWorldFrame), NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "GpuWorld Ring0FrameBuf", &sRing0FrameBuf) &&
				createBuf(8u * Ring0World::kMaxRing0Instances * (UINT)sizeof(DrawIndexedIndirectCmd), NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_INDIRECT | NVR_EXT_BUFFER_TRANSFER_DST, "GpuWorld Ring0IndirectBuf", &sRing0IndirectBuf) &&
				createBuf(kStatsBytes, NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_INDIRECT | NVR_EXT_BUFFER_TRANSFER_DST, "GpuWorld Ring0CountBuf", &sRing0CountBuf) &&
				createBuf(Ring0World::kMaxRing0Instances * (UINT)sizeof(UInt32), NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "GpuWorld Ring0RejectedBuf", &sRing0RejectedBuf);
			if (r0Ok && sRing0IndirectBuf) {
				ext->ClearBuffer(sRing0IndirectBuf, 0, 8u * Ring0World::kMaxRing0Instances * sizeof(DrawIndexedIndirectCmd), 0);
				sRing0Ready = true;
			} else {
				DxvkCompute::Drop(sRing0RejectedBuf);
				DxvkCompute::Drop(sRing0CountBuf);
				DxvkCompute::Drop(sRing0IndirectBuf);
				DxvkCompute::Drop(sRing0FrameBuf);
				DxvkCompute::Drop(sRing0InstBuf);
				Logger::Log("[WARNING] GpuDrivenWorld: Ring-0 persistent buffers failed to init; leaving Ring-0 off");
			}
		}
		ok = ok && createBuf(64u, NVR_EXT_BUFFER_STORAGE, "GpuWorld DummyPrevHiz", &sDummyHizBuf);
		ok = ok && createBuf(kMaxShadowInstances * sizeof(GpuShadowInstance), NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "GpuShadow InstBuf", &sShadowInstBuf);
		ok = ok && createBuf(kMaxShadowInstances * sizeof(DrawIndexedIndirectCmd), NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_INDIRECT | NVR_EXT_BUFFER_TRANSFER_DST, "GpuShadow IndBuf", &sShadowIndBuf);
		ok = ok && createBuf(kMaxShadowBones * 12u * sizeof(float), NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "GpuShadow BoneBuf", &sShadowBoneBuf);
		ok = ok && EnsureMidHizCapacity(262144u);
		if (ok && sIndirectBuf)      ext->ClearBuffer(sIndirectBuf, 0, 8u * kMaxInstances * sizeof(DrawIndexedIndirectCmd), 0);
		if (ok && sOuterIndirectBuf) ext->ClearBuffer(sOuterIndirectBuf, 0, 8u * kMaxInstances * sizeof(DrawIndexedIndirectCmd), 0);
		if (ok && sBoneBufs[0])   ext->ClearBuffer(sBoneBufs[0], 0, kMaxBones * 12u * sizeof(float), 0);
		if (ok && sBoneBufs[1])   ext->ClearBuffer(sBoneBufs[1], 0, kMaxBones * 12u * sizeof(float), 0);
		if (ok && sShadowIndBuf)  ext->ClearBuffer(sShadowIndBuf, 0, kMaxShadowInstances * sizeof(DrawIndexedIndirectCmd), 0);
		if (ok && sShadowBoneBuf) ext->ClearBuffer(sShadowBoneBuf, 0, kMaxShadowBones * 12u * sizeof(float), 0);
		InitMatDefault(sOuterMatDescs, sOuterMatMap);
		sOuterMatDirty = true;
		sInnerMatDescs.clear();
		ResetInnerMatTable();
		sHasCoatedInsts = false;

		if (ok && sReadback) {
			for (int i = 0; i < 4; i++) {
				if (FAILED(sReadback->CreateReadbackBuffer(kStatsBytes, "GpuWorld StatsRb", &sStatsRb[i]))) {
					DxvkCompute::Drop(sStatsRb[i]);
				}
			}
		}

		// Compute pipelines
		if (ok) {
			const NVR_EXT_BINDING_DESC hizBaseB[] = {
				{ 0, 0, NVR_EXT_BIND_SAMPLED_IMAGE,  0, NVR_EXT_VIEW_2D, FALSE, 0 },
				{ 0, 1, NVR_EXT_BIND_STORAGE_BUFFER, 0, NVR_EXT_VIEW_2D, TRUE,  0 },
			};
			ok = CreateSpirvComputePipeline("GpuWorldHizBase", hizBaseB, _countof(hizBaseB), 32, &sHizBasePipe);
		}
		if (ok) {
			const NVR_EXT_BINDING_DESC hizMipB[] = {
				{ 0, 0, NVR_EXT_BIND_STORAGE_BUFFER, 0, NVR_EXT_VIEW_2D, TRUE, 0 },
			};
			ok = CreateSpirvComputePipeline("GpuWorldHizMip", hizMipB, _countof(hizMipB), 32, &sHizMipPipe);
		}
		if (ok) {
			const NVR_EXT_BINDING_DESC cullB[] = {
				{ 0, 0, NVR_EXT_BIND_STORAGE_BUFFER, 0, NVR_EXT_VIEW_2D, FALSE, 0 }, // FrameBuf
				{ 0, 1, NVR_EXT_BIND_STORAGE_BUFFER, 1, NVR_EXT_VIEW_2D, FALSE, 0 }, // InstancesBuf
				{ 0, 2, NVR_EXT_BIND_STORAGE_BUFFER, 2, NVR_EXT_VIEW_2D, FALSE, 0 }, // PrevHizBuf
				{ 0, 3, NVR_EXT_BIND_STORAGE_BUFFER, 3, NVR_EXT_VIEW_2D, FALSE, 0 }, // MidHizBuf
				{ 0, 4, NVR_EXT_BIND_STORAGE_BUFFER, 4, NVR_EXT_VIEW_2D, TRUE,  0 }, // IndirectBuf
				{ 0, 5, NVR_EXT_BIND_STORAGE_BUFFER, 5, NVR_EXT_VIEW_2D, TRUE,  0 }, // CountBuf
				{ 0, 6, NVR_EXT_BIND_STORAGE_BUFFER, 6, NVR_EXT_VIEW_2D, TRUE,  0 }, // RejectBuf
			};
			ok = CreateSpirvComputePipeline("GpuWorldCullPass1", cullB, _countof(cullB), 0, &sCull1Pipe);
			ok = ok && CreateSpirvComputePipeline("GpuWorldCullPass2", cullB, _countof(cullB), 0, &sCull2Pipe);
		}

		// Bindless graphics pipelines (main GBuffer world + compact outer + coat + sun shadow opaque/alpha)
		if (ok) {
			std::vector<char> vsWords, ovsWords, fsWords, fsOpaqueWords, fsCoatWords, fsPayloadWords, fsCoatPayloadWords;
			ok = DxvkCompute::LoadSpirv("GpuWorld.vert", vsWords)
				&& DxvkCompute::LoadSpirv("GpuWorldOuter.vert", ovsWords)
				&& DxvkCompute::LoadSpirv("GpuWorld.frag", fsWords)
				&& DxvkCompute::LoadSpirv("GpuWorldOpaque.frag", fsOpaqueWords)
				&& DxvkCompute::LoadSpirv("GpuWorldCoat.frag", fsCoatWords)
				&& DxvkCompute::LoadSpirv("GpuWorldPayload.frag", fsPayloadWords)
				&& DxvkCompute::LoadSpirv("GpuWorldCoatPayload.frag", fsCoatPayloadWords);
			if (ok) {
				NVR_EXT_BINDLESS_PIPELINE_DESC pdesc = {};
				pdesc.pVertexSpirv       = vsWords.data();
				pdesc.VertexSpirvSize    = (UINT)vsWords.size();
				pdesc.pFragmentSpirv     = fsWords.data();
				pdesc.FragmentSpirvSize  = (UINT)fsWords.size();
				pdesc.StorageBufferCount = 5u;
				pdesc.PushConstantSize   = 16u;
				pdesc.ColorTargetCount   = 4u;
				pdesc.Blend              = NVR_EXT_BLEND_NONE;
				pdesc.pDebugName         = "GpuWorld Pipeline";
				ok = SUCCEEDED(sBindless->CreateBindlessPipeline(&pdesc, &sDrawPipe)) && sDrawPipe;
			}
			if (ok) {
				NVR_EXT_BINDLESS_PIPELINE_DESC pdesc = {};
				pdesc.pVertexSpirv       = vsWords.data();
				pdesc.VertexSpirvSize    = (UINT)vsWords.size();
				pdesc.pFragmentSpirv     = fsOpaqueWords.data();
				pdesc.FragmentSpirvSize  = (UINT)fsOpaqueWords.size();
				pdesc.StorageBufferCount = 5u;
				pdesc.PushConstantSize   = 16u;
				pdesc.ColorTargetCount   = 4u;
				pdesc.Blend              = NVR_EXT_BLEND_NONE;
				pdesc.pDebugName         = "GpuWorld Opaque Pipeline";
				ok = SUCCEEDED(sBindless->CreateBindlessPipeline(&pdesc, &sDrawOpaquePipe)) && sDrawOpaquePipe;
			}
			if (ok) {
				NVR_EXT_BINDLESS_PIPELINE_DESC pdesc = {};
				pdesc.pVertexSpirv       = ovsWords.data();
				pdesc.VertexSpirvSize    = (UINT)ovsWords.size();
				pdesc.pFragmentSpirv     = fsWords.data();
				pdesc.FragmentSpirvSize  = (UINT)fsWords.size();
				pdesc.StorageBufferCount = 5u;
				pdesc.PushConstantSize   = 16u;
				pdesc.ColorTargetCount   = 4u;
				pdesc.Blend              = NVR_EXT_BLEND_NONE;
				pdesc.pDebugName         = "GpuWorld Outer Pipeline";
				ok = SUCCEEDED(sBindless->CreateBindlessPipeline(&pdesc, &sOuterDrawPipe)) && sOuterDrawPipe;
			}
			if (ok) {
				NVR_EXT_BINDLESS_PIPELINE_DESC pdesc = {};
				pdesc.pVertexSpirv       = ovsWords.data();
				pdesc.VertexSpirvSize    = (UINT)ovsWords.size();
				pdesc.pFragmentSpirv     = fsOpaqueWords.data();
				pdesc.FragmentSpirvSize  = (UINT)fsOpaqueWords.size();
				pdesc.StorageBufferCount = 5u;
				pdesc.PushConstantSize   = 16u;
				pdesc.ColorTargetCount   = 4u;
				pdesc.Blend              = NVR_EXT_BLEND_NONE;
				pdesc.pDebugName         = "GpuWorld Outer Opaque Pipeline";
				ok = SUCCEEDED(sBindless->CreateBindlessPipeline(&pdesc, &sOuterDrawOpaquePipe)) && sOuterDrawOpaquePipe;
			}
			if (ok) {
				NVR_EXT_BINDLESS_PIPELINE_DESC pdesc = {};
				pdesc.pVertexSpirv       = vsWords.data();
				pdesc.VertexSpirvSize    = (UINT)vsWords.size();
				pdesc.pFragmentSpirv     = fsCoatWords.data();
				pdesc.FragmentSpirvSize  = (UINT)fsCoatWords.size();
				pdesc.StorageBufferCount = 5u;
				pdesc.PushConstantSize   = 16u;
				pdesc.ColorTargetCount   = 2u;
				pdesc.Blend              = NVR_EXT_BLEND_NONE;
				pdesc.pDebugName         = "GpuWorld Coat Pipeline";
				ok = SUCCEEDED(sBindless->CreateBindlessPipeline(&pdesc, &sCoatPipe)) && sCoatPipe;
			}
			if (ok) {
				NVR_EXT_BINDLESS_PIPELINE_DESC pdesc = {};
				pdesc.pVertexSpirv       = vsWords.data();
				pdesc.VertexSpirvSize    = (UINT)vsWords.size();
				pdesc.pFragmentSpirv     = fsPayloadWords.data();
				pdesc.FragmentSpirvSize  = (UINT)fsPayloadWords.size();
				pdesc.StorageBufferCount = 5u;
				pdesc.PushConstantSize   = 16u;
				pdesc.ColorTargetCount   = 1u;
				pdesc.Blend              = NVR_EXT_BLEND_NONE;
				pdesc.pDebugName         = "GpuWorld Payload Pipeline";
				ok = SUCCEEDED(sBindless->CreateBindlessPipeline(&pdesc, &sPayloadPipe)) && sPayloadPipe;
			}
			if (ok) {
				NVR_EXT_BINDLESS_PIPELINE_DESC pdesc = {};
				pdesc.pVertexSpirv       = ovsWords.data();
				pdesc.VertexSpirvSize    = (UINT)ovsWords.size();
				pdesc.pFragmentSpirv     = fsPayloadWords.data();
				pdesc.FragmentSpirvSize  = (UINT)fsPayloadWords.size();
				pdesc.StorageBufferCount = 5u;
				pdesc.PushConstantSize   = 16u;
				pdesc.ColorTargetCount   = 1u;
				pdesc.Blend              = NVR_EXT_BLEND_NONE;
				pdesc.pDebugName         = "GpuWorld Outer Payload Pipeline";
				ok = SUCCEEDED(sBindless->CreateBindlessPipeline(&pdesc, &sOuterPayloadPipe)) && sOuterPayloadPipe;
			}
			if (ok) {
				NVR_EXT_BINDLESS_PIPELINE_DESC pdesc = {};
				pdesc.pVertexSpirv       = vsWords.data();
				pdesc.VertexSpirvSize    = (UINT)vsWords.size();
				pdesc.pFragmentSpirv     = fsCoatPayloadWords.data();
				pdesc.FragmentSpirvSize  = (UINT)fsCoatPayloadWords.size();
				pdesc.StorageBufferCount = 5u;
				pdesc.PushConstantSize   = 16u;
				pdesc.ColorTargetCount   = 3u;
				pdesc.Blend              = NVR_EXT_BLEND_NONE;
				pdesc.pDebugName         = "GpuWorld Coat+Payload Pipeline";
				ok = SUCCEEDED(sBindless->CreateBindlessPipeline(&pdesc, &sCoatPayloadPipe)) && sCoatPayloadPipe;
			}
		}
		if (ok) {
			std::vector<char> shVsWords, shOvsWords, shOpaqueWords, shAlphaWords;
			ok = DxvkCompute::LoadSpirv("GpuShadow.vert", shVsWords) &&
				DxvkCompute::LoadSpirv("GpuShadowOuter.vert", shOvsWords) &&
				DxvkCompute::LoadSpirv("GpuShadowOpaque.frag", shOpaqueWords) &&
				DxvkCompute::LoadSpirv("GpuShadowAlpha.frag", shAlphaWords);
			if (ok) {
				NVR_EXT_BINDLESS_PIPELINE_DESC pdesc = {};
				pdesc.pVertexSpirv       = shVsWords.data();
				pdesc.VertexSpirvSize    = (UINT)shVsWords.size();
				pdesc.pFragmentSpirv     = shOpaqueWords.data();
				pdesc.FragmentSpirvSize  = (UINT)shOpaqueWords.size();
				pdesc.StorageBufferCount = 3u;
				pdesc.PushConstantSize   = sizeof(ShadowPushData);
				pdesc.ColorTargetCount   = 1u;
				pdesc.Blend              = NVR_EXT_BLEND_NONE;
				pdesc.pDebugName         = "GpuShadow Opaque";
				ok = SUCCEEDED(sBindless->CreateBindlessPipeline(&pdesc, &sShadowOpaquePipe)) && sShadowOpaquePipe;
				if (ok) {
					pdesc.pFragmentSpirv    = shAlphaWords.data();
					pdesc.FragmentSpirvSize = (UINT)shAlphaWords.size();
					pdesc.pDebugName        = "GpuShadow Alpha";
					ok = SUCCEEDED(sBindless->CreateBindlessPipeline(&pdesc, &sShadowAlphaPipe)) && sShadowAlphaPipe;
				}
				if (ok) {
					pdesc.pVertexSpirv      = shOvsWords.data();
					pdesc.VertexSpirvSize   = (UINT)shOvsWords.size();
					pdesc.pFragmentSpirv    = shOpaqueWords.data();
					pdesc.FragmentSpirvSize = (UINT)shOpaqueWords.size();
					pdesc.pDebugName        = "GpuShadow Outer Opaque";
					ok = SUCCEEDED(sBindless->CreateBindlessPipeline(&pdesc, &sOuterShadowOpaquePipe)) && sOuterShadowOpaquePipe;
				}
				if (ok) {
					pdesc.pFragmentSpirv    = shAlphaWords.data();
					pdesc.FragmentSpirvSize = (UINT)shAlphaWords.size();
					pdesc.pDebugName        = "GpuShadow Outer Alpha";
					ok = SUCCEEDED(sBindless->CreateBindlessPipeline(&pdesc, &sOuterShadowAlphaPipe)) && sOuterShadowAlphaPipe;
				}
			}
		}
		if (ok && sRing0Ready) {
			const bool r0ShBufOk =
				createBuf((UINT)sizeof(Ring0ShadowCullFrame), NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "GpuShadow Ring0CullFrameBuf", &sRing0ShadowFrameBuf) &&
				createBuf(4u * Ring0World::kMaxRing0Instances * (UINT)sizeof(DrawIndexedIndirectCmd), NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_INDIRECT | NVR_EXT_BUFFER_TRANSFER_DST, "GpuShadow Ring0IndBuf", &sRing0ShadowIndBuf) &&
				createBuf(64u, NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_INDIRECT | NVR_EXT_BUFFER_TRANSFER_DST, "GpuShadow Ring0CountBuf", &sRing0ShadowCountBuf);
			bool r0ShPipeOk = false;
			if (r0ShBufOk && sRing0ShadowIndBuf) {
				ext->ClearBuffer(sRing0ShadowIndBuf, 0, 4u * Ring0World::kMaxRing0Instances * sizeof(DrawIndexedIndirectCmd), 0);
				const NVR_EXT_BINDING_DESC r0ShCullB[] = {
					{ 0, 0, NVR_EXT_BIND_STORAGE_BUFFER, 0, NVR_EXT_VIEW_2D, FALSE, 0 },
					{ 0, 1, NVR_EXT_BIND_STORAGE_BUFFER, 1, NVR_EXT_VIEW_2D, FALSE, 0 },
					{ 0, 2, NVR_EXT_BIND_STORAGE_BUFFER, 2, NVR_EXT_VIEW_2D, TRUE,  0 },
					{ 0, 3, NVR_EXT_BIND_STORAGE_BUFFER, 3, NVR_EXT_VIEW_2D, TRUE,  0 },
				};
				std::vector<char> r0ShVsWords, r0ShOpWords, r0ShAlWords;
				r0ShPipeOk = CreateSpirvComputePipeline("GpuShadowRing0Cull", r0ShCullB, _countof(r0ShCullB), 0, &sRing0ShadowCullPipe) &&
					DxvkCompute::LoadSpirv("GpuShadowRing0.vert", r0ShVsWords) &&
					DxvkCompute::LoadSpirv("GpuShadowOpaque.frag", r0ShOpWords) &&
					DxvkCompute::LoadSpirv("GpuShadowAlpha.frag", r0ShAlWords);
				if (r0ShPipeOk) {
					NVR_EXT_BINDLESS_PIPELINE_DESC pdesc = {};
					pdesc.pVertexSpirv       = r0ShVsWords.data();
					pdesc.VertexSpirvSize    = (UINT)r0ShVsWords.size();
					pdesc.pFragmentSpirv     = r0ShOpWords.data();
					pdesc.FragmentSpirvSize  = (UINT)r0ShOpWords.size();
					pdesc.StorageBufferCount = 2u;
					pdesc.PushConstantSize   = sizeof(ShadowRing0Push);
					pdesc.ColorTargetCount   = 1u;
					pdesc.Blend              = NVR_EXT_BLEND_NONE;
					pdesc.pDebugName         = "GpuShadow Ring0 Opaque";
					r0ShPipeOk = SUCCEEDED(sBindless->CreateBindlessPipeline(&pdesc, &sRing0ShadowOpaquePipe)) && sRing0ShadowOpaquePipe;
					if (r0ShPipeOk) {
						pdesc.pFragmentSpirv    = r0ShAlWords.data();
						pdesc.FragmentSpirvSize = (UINT)r0ShAlWords.size();
						pdesc.pDebugName        = "GpuShadow Ring0 Alpha";
						r0ShPipeOk = SUCCEEDED(sBindless->CreateBindlessPipeline(&pdesc, &sRing0ShadowAlphaPipe)) && sRing0ShadowAlphaPipe;
					}
				}
			}
			if (r0ShBufOk && r0ShPipeOk) {
				sRing0ShadowReady = true;
			} else {
				DxvkCompute::Drop(sRing0ShadowAlphaPipe);
				DxvkCompute::Drop(sRing0ShadowOpaquePipe);
				DxvkCompute::Drop(sRing0ShadowCullPipe);
				DxvkCompute::Drop(sRing0ShadowCountBuf);
				DxvkCompute::Drop(sRing0ShadowIndBuf);
				DxvkCompute::Drop(sRing0ShadowFrameBuf);
				Logger::Log("[WARNING] GpuDrivenWorld: Ring-0 shadow buffers/pipelines failed to init; keeping Ring-0 shadows on CPU walk");
			}
		}
		if (ok) {
			std::vector<char> cbVsWords, cbOpaqueWords, cbAlphaWords;
			ok = DxvkCompute::LoadSpirv("GpuCubeShadow.vert", cbVsWords) &&
				DxvkCompute::LoadSpirv("GpuCubeShadowOpaque.frag", cbOpaqueWords) &&
				DxvkCompute::LoadSpirv("GpuCubeShadowAlpha.frag", cbAlphaWords);
			if (ok) {
				NVR_EXT_BINDLESS_PIPELINE_DESC pdesc = {};
				pdesc.pVertexSpirv       = cbVsWords.data();
				pdesc.VertexSpirvSize    = (UINT)cbVsWords.size();
				pdesc.pFragmentSpirv     = cbOpaqueWords.data();
				pdesc.FragmentSpirvSize  = (UINT)cbOpaqueWords.size();
				pdesc.StorageBufferCount = 3u;
				pdesc.PushConstantSize   = sizeof(CubeShadowPushData);
				pdesc.ColorTargetCount   = 1u;
				pdesc.Blend              = NVR_EXT_BLEND_NONE;
				pdesc.pDebugName         = "GpuCubeShadow Opaque";
				ok = SUCCEEDED(sBindless->CreateBindlessPipeline(&pdesc, &sCubeShadowOpaquePipe)) && sCubeShadowOpaquePipe;
				if (ok) {
					pdesc.pFragmentSpirv    = cbAlphaWords.data();
					pdesc.FragmentSpirvSize = (UINT)cbAlphaWords.size();
					pdesc.pDebugName        = "GpuCubeShadow Alpha";
					ok = SUCCEEDED(sBindless->CreateBindlessPipeline(&pdesc, &sCubeShadowAlphaPipe)) && sCubeShadowAlphaPipe;
				}
				if (ok && DxvkCompute::Info().ExtVersionMinor >= 7u) {
					pdesc.pFragmentSpirv    = cbOpaqueWords.data();
					pdesc.FragmentSpirvSize = (UINT)cbOpaqueWords.size();
					pdesc.Blend             = NVR_EXT_BLEND_MIN;
					pdesc.pDebugName        = "GpuCubeShadowMin Opaque";
					if (FAILED(sBindless->CreateBindlessPipeline(&pdesc, &sCubeShadowMinOpaquePipe)))
						sCubeShadowMinOpaquePipe = nullptr;
					pdesc.pFragmentSpirv    = cbAlphaWords.data();
					pdesc.FragmentSpirvSize = (UINT)cbAlphaWords.size();
					pdesc.pDebugName        = "GpuCubeShadowMin Alpha";
					if (FAILED(sBindless->CreateBindlessPipeline(&pdesc, &sCubeShadowMinAlphaPipe)))
						sCubeShadowMinAlphaPipe = nullptr;
				}
			}
		}

		// Optional GPU-driven 3D reflection world cubemap pipelines & params buffer
		sReflCubeReady = false;
		if (ok) {
			bool reflOk = createBuf(21u * 16u, NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "GpuReflCube Params", &sReflCubeParamsBuf);
			std::vector<char> rcVsWords, rcOvsWords, rcOpaqueWords, rcAlphaWords;
			reflOk = reflOk &&
				DxvkCompute::LoadSpirv("GpuReflCube.vert", rcVsWords) &&
				DxvkCompute::LoadSpirv("GpuReflCubeOuter.vert", rcOvsWords) &&
				DxvkCompute::LoadSpirv("GpuReflCubeOpaque.frag", rcOpaqueWords) &&
				DxvkCompute::LoadSpirv("GpuReflCubeAlpha.frag", rcAlphaWords);
			if (reflOk) {
				NVR_EXT_BINDLESS_PIPELINE_DESC pdesc = {};
				pdesc.pVertexSpirv       = rcVsWords.data();
				pdesc.VertexSpirvSize    = (UINT)rcVsWords.size();
				pdesc.pFragmentSpirv     = rcOpaqueWords.data();
				pdesc.FragmentSpirvSize  = (UINT)rcOpaqueWords.size();
				pdesc.StorageBufferCount = 4u;
				pdesc.PushConstantSize   = sizeof(ShadowPushData);
				pdesc.ColorTargetCount   = 1u;
				pdesc.Blend              = NVR_EXT_BLEND_NONE;
				pdesc.pDebugName         = "GpuReflCube Opaque";
				reflOk = SUCCEEDED(sBindless->CreateBindlessPipeline(&pdesc, &sReflCubeOpaquePipe)) && sReflCubeOpaquePipe;
				if (reflOk) {
					pdesc.pFragmentSpirv    = rcAlphaWords.data();
					pdesc.FragmentSpirvSize = (UINT)rcAlphaWords.size();
					pdesc.pDebugName        = "GpuReflCube Alpha";
					reflOk = SUCCEEDED(sBindless->CreateBindlessPipeline(&pdesc, &sReflCubeAlphaPipe)) && sReflCubeAlphaPipe;
				}
				if (reflOk) {
					pdesc.pVertexSpirv      = rcOvsWords.data();
					pdesc.VertexSpirvSize   = (UINT)rcOvsWords.size();
					pdesc.pFragmentSpirv    = rcOpaqueWords.data();
					pdesc.FragmentSpirvSize = (UINT)rcOpaqueWords.size();
					pdesc.pDebugName        = "GpuReflCube Outer Opaque";
					reflOk = SUCCEEDED(sBindless->CreateBindlessPipeline(&pdesc, &sOuterReflCubeOpaquePipe)) && sOuterReflCubeOpaquePipe;
				}
				if (reflOk) {
					pdesc.pFragmentSpirv    = rcAlphaWords.data();
					pdesc.FragmentSpirvSize = (UINT)rcAlphaWords.size();
					pdesc.pDebugName        = "GpuReflCube Outer Alpha";
					reflOk = SUCCEEDED(sBindless->CreateBindlessPipeline(&pdesc, &sOuterReflCubeAlphaPipe)) && sOuterReflCubeAlphaPipe;
				}
			}
			if (!reflOk) {
				DxvkCompute::Drop(sOuterReflCubeAlphaPipe);
				DxvkCompute::Drop(sOuterReflCubeOpaquePipe);
				DxvkCompute::Drop(sReflCubeAlphaPipe);
				DxvkCompute::Drop(sReflCubeOpaquePipe);
				DxvkCompute::Drop(sReflCubeParamsBuf);
			}
			sReflCubeReady = reflOk;
		}

		// GDW-12: Grass (~113.8 MiB) and SpeedTree leaf (~14.7 MiB) buffers/pipelines are allocated lazily
		// via EnsureGrassInitialized() / EnsureLeafInitialized() on first exterior grass/leaf observation
		// instead of pinning ~128.5 MiB VRAM in interiors or on startup.
		sGrassReady = false;
		sGrassInitAttempted = false;
		sLeafReady = false;
		sLeafInitAttempted = false;
		// Phase D2: single-target order-independent static blended overlay pipelines
		sBlendPipeReady = false;
		if (ok) {
			std::vector<char> bVsWords, bFsWords;
			const bool bOk =
				createBuf(kMaxBlendInstances * (UINT)sizeof(GpuWorldInstance), NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "GpuWorld BlendInstBuf", &sBlendInstBuf) &&
				createBuf(kMaxBlendInstances * (UINT)sizeof(DrawIndexedIndirectCmd), NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_INDIRECT | NVR_EXT_BUFFER_TRANSFER_DST, "GpuWorld BlendIndirectBuf", &sBlendIndirectBuf) &&
				DxvkCompute::LoadSpirv("GpuWorldBlend.vert", bVsWords) &&
				DxvkCompute::LoadSpirv("GpuWorldBlend.frag", bFsWords);
			if (bOk) {
				NVR_EXT_BINDLESS_PIPELINE_DESC bp = {};
				bp.pVertexSpirv       = bVsWords.data();
				bp.VertexSpirvSize    = (UINT)bVsWords.size();
				bp.pFragmentSpirv     = bFsWords.data();
				bp.FragmentSpirvSize  = (UINT)bFsWords.size();
				bp.StorageBufferCount = 3u;
				bp.PushConstantSize   = 16u;
				bp.ColorTargetCount   = 1u;
				bp.Blend              = NVR_EXT_BLEND_ALPHA;
				bp.pDebugName         = "GpuWorld Blend Alpha";
				const bool okA = SUCCEEDED(sBindless->CreateBindlessPipeline(&bp, &sBlendAlphaPipe)) && sBlendAlphaPipe;
				bp.Blend              = NVR_EXT_BLEND_ADD;
				bp.pDebugName         = "GpuWorld Blend Add";
				const bool okAdd = okA && SUCCEEDED(sBindless->CreateBindlessPipeline(&bp, &sBlendAddPipe)) && sBlendAddPipe;
				bp.Blend              = NVR_EXT_BLEND_MULTIPLY;
				bp.pDebugName         = "GpuWorld Blend Mul";
				const bool okMul = okAdd && SUCCEEDED(sBindless->CreateBindlessPipeline(&bp, &sBlendMulPipe)) && sBlendMulPipe;
				sBlendPipeReady = okMul;
			}
			if (!sBlendPipeReady) {
				DxvkCompute::Drop(sBlendMulPipe);
				DxvkCompute::Drop(sBlendAddPipe);
				DxvkCompute::Drop(sBlendAlphaPipe);
				DxvkCompute::Drop(sBlendIndirectBuf);
				DxvkCompute::Drop(sBlendInstBuf);
				Logger::Log("[WARNING] GpuDrivenWorld: Phase D2 blend overlay pipelines failed to init; leaving blended overlays on D3D9");
			}
		}

		// Phase 7: Pure-Vulkan GDW ObjectMotion pipeline + buffers (optional; falls back cleanly to D3D9 if unavailable)
		sMotionReady = false;
		if (ok) {
			const bool mBufOk =
				createBuf(kMaxMotionInstances * (UINT)sizeof(GpuMotionEntry), NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "GpuWorld MotionInstBuf", &sMotionInstBuf) &&
				createBuf(kMaxMotionInstances * (UINT)sizeof(DrawIndexedIndirectCmd), NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_INDIRECT | NVR_EXT_BUFFER_TRANSFER_DST, "GpuWorld MotionIndBuf", &sMotionIndBuf);
			std::vector<char> mVsWords, mFsWords;
			if (mBufOk && DxvkCompute::LoadSpirv("GpuWorldMotion.vert", mVsWords) && DxvkCompute::LoadSpirv("GpuWorldMotion.frag", mFsWords)) {
				NVR_EXT_BINDLESS_PIPELINE_DESC mp = {};
				mp.pVertexSpirv       = mVsWords.data();
				mp.VertexSpirvSize    = (UINT)mVsWords.size();
				mp.pFragmentSpirv     = mFsWords.data();
				mp.FragmentSpirvSize  = (UINT)mFsWords.size();
				mp.StorageBufferCount = 6u;
				mp.PushConstantSize   = sizeof(MotionPushData);
				mp.ColorTargetCount   = 1u;
				mp.Blend              = NVR_EXT_BLEND_NONE;
				mp.pDebugName         = "GpuWorld ObjectMotion";
				sMotionReady = SUCCEEDED(sBindless->CreateBindlessPipeline(&mp, &sMotionPipe)) && sMotionPipe;
			}
			if (!sMotionReady) {
				DxvkCompute::Drop(sMotionPipe);
				DxvkCompute::Drop(sMotionIndBuf);
				DxvkCompute::Drop(sMotionInstBuf);
				Logger::Log("[WARNING] GpuDrivenWorld: Phase 7 ObjectMotion pipeline failed to init; keeping D3D9 ObjectMotion");
			}
		}

		if (!ok) {
			Logger::Log("[ERROR] GpuDrivenWorld: failed to allocate Vulkan buffers or pipelines; staying off");
			ReleaseResources();
			sInitAttempted = true;
			Stats.available = false;
			return false;
		}

		sReady = true;
		sInitedResources = true;
		sVertAlloc.Reset(kMaxVertices);
		sIdxAlloc.Reset(kMaxIndices);
		sRetiredMeshSpans.clear();
		Stats.available = true;
		Logger::Log("UNOFFICIAL GpuDrivenWorld: initialized (maxTextures=%u, indirectCount=%s, grass=lazy, leaves=lazy, motion=%s)",
			info.MaxTextures, info.HasDrawIndirectCount ? "yes" : "fallback", sMotionReady ? "ready" : "off");
		return true;
	}

	// GDW-12 + GDW-10: Lazy GPU grass card buffers/pipelines (~114 MiB VRAM) allocated only on first exterior grass draw.
	bool EnsureGrassInitialized() {
		if (sGrassReady) return true;
		if (sGrassInitAttempted || !sReady || !sBindless) return false;
		sGrassInitAttempted = true;
		ID3D9NvrExt* ext = DxvkCompute::Extension();
		if (!ext) return false;

		bool grassOk = true;
		auto allocGrassBuf = [&](ID3D9NvrExtBuffer*& dst, UINT bytes, UINT usage, const char* name) {
			if (!grassOk) return;
			NVR_EXT_BUFFER_DESC bd = { bytes, usage, name };
			if (FAILED(ext->CreateBuffer(&bd, &dst)) || !dst) {
				dst = nullptr;
				grassOk = false;
			}
		};
		allocGrassBuf(sGrassFrameBuf,   sizeof(GpuGrassFrame),                                                                  NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST,                         "GpuGrass Frame");
		allocGrassBuf(sGrassBatchBuf,   kMaxGrassBatches * (UINT)sizeof(GpuGrassBatch),                                         NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST,                         "GpuGrass Batches");
		allocGrassBuf(sGrassTuftBuf,    kMaxGrassTufts * 16u,                                                                   NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST,                         "GpuGrass Tufts");
		allocGrassBuf(sGrassVisBuf,     kGrassRingCount * 2u * kMaxGrassVisPerBucket * (UINT)sizeof(GpuGrassVisibleTuft),       NVR_EXT_BUFFER_STORAGE,                                                       "GpuGrass Vis");
		allocGrassBuf(sGrassIndBuf,     kGrassRingCount * kMaxGrassBatches * (UINT)sizeof(DrawIndexedIndirectCmd),              NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_INDIRECT | NVR_EXT_BUFFER_TRANSFER_DST, "GpuGrass Indirect");
		allocGrassBuf(sGrassCountBuf,   kGrassStatsBytes,                                                                       NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_INDIRECT | NVR_EXT_BUFFER_TRANSFER_SRC | NVR_EXT_BUFFER_TRANSFER_DST, "GpuGrass Counts");
		allocGrassBuf(sGrassTerrainBuf, kGrassTerrainBytes,                                                                     NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST,                         "GpuGrass TerrainSnap");
		allocGrassBuf(sGrassChunkBuf,   kMaxGrassChunks * 8u,                                                                   NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST,                         "GpuGrass Chunks");
		if (grassOk && sGrassTerrainBuf)
			ext->ClearBuffer(sGrassTerrainBuf, 0, kGrassTerrainBytes, 0);
		if (grassOk && sGrassIndBuf)
			ext->ClearBuffer(sGrassIndBuf, 0, kGrassRingCount * kMaxGrassBatches * (UINT)sizeof(DrawIndexedIndirectCmd), 0);
		if (grassOk && sReadback) {
			if (FAILED(sReadback->CreateReadbackBuffer(kGrassStatsBytes, "GpuGrass StatsRb", &sGrassCountRb))) {
				DxvkCompute::Drop(sGrassCountRb);
			}
		}

		if (grassOk) {
			const NVR_EXT_BINDING_DESC grassCullB[] = {
				{ 0, 0, NVR_EXT_BIND_STORAGE_BUFFER, 0, NVR_EXT_VIEW_2D, FALSE, 0 }, // FrameBuf
				{ 0, 1, NVR_EXT_BIND_STORAGE_BUFFER, 1, NVR_EXT_VIEW_2D, FALSE, 0 }, // BatchBuf
				{ 0, 2, NVR_EXT_BIND_STORAGE_BUFFER, 2, NVR_EXT_VIEW_2D, FALSE, 0 }, // TuftBuf
				{ 0, 3, NVR_EXT_BIND_STORAGE_BUFFER, 3, NVR_EXT_VIEW_2D, FALSE, 0 }, // PrevHizBuf
				{ 0, 4, NVR_EXT_BIND_STORAGE_BUFFER, 4, NVR_EXT_VIEW_2D, TRUE,  0 }, // VisBuf
				{ 0, 5, NVR_EXT_BIND_STORAGE_BUFFER, 5, NVR_EXT_VIEW_2D, TRUE,  0 }, // IndirectBuf
				{ 0, 6, NVR_EXT_BIND_STORAGE_BUFFER, 6, NVR_EXT_VIEW_2D, TRUE,  0 }, // CountBuf
				{ 0, 7, NVR_EXT_BIND_STORAGE_BUFFER, 7, NVR_EXT_VIEW_2D, FALSE, 0 }, // ChunkBuf (GDW-10)
			};
			grassOk = CreateSpirvComputePipeline("GpuGrassCardCull", grassCullB, _countof(grassCullB), sizeof(GrassCullPushData), &sGrassCullPipe) && sGrassCullPipe;
		}
		if (grassOk) {
			const NVR_EXT_BINDING_DESC grassTerrainB[] = {
				{ 0, 0, NVR_EXT_BIND_SAMPLED_IMAGE,  0, NVR_EXT_VIEW_2D, FALSE, 0 },
				{ 0, 1, NVR_EXT_BIND_SAMPLED_IMAGE,  1, NVR_EXT_VIEW_2D, FALSE, 0 },
				{ 0, 2, NVR_EXT_BIND_SAMPLED_IMAGE,  2, NVR_EXT_VIEW_2D, FALSE, 0 },
				{ 0, 3, NVR_EXT_BIND_STORAGE_BUFFER, 0, NVR_EXT_VIEW_2D, TRUE,  0 },
			};
			if (!CreateSpirvComputePipeline("GpuGrassTerrainSnap", grassTerrainB, _countof(grassTerrainB), 32u, &sGrassTerrainPipe)) {
				sGrassTerrainPipe = nullptr;
			}
		}
		if (grassOk) {
			std::vector<char> vsWords, fsWords;
			grassOk = DxvkCompute::LoadSpirv("GpuGrassCard.vert", vsWords) && DxvkCompute::LoadSpirv("GpuGrassCard.frag", fsWords);
			if (grassOk) {
				NVR_EXT_BINDLESS_PIPELINE_DESC pdesc = {};
				pdesc.pVertexSpirv       = vsWords.data();
				pdesc.VertexSpirvSize    = (UINT)vsWords.size();
				pdesc.pFragmentSpirv     = fsWords.data();
				pdesc.FragmentSpirvSize  = (UINT)fsWords.size();
				pdesc.StorageBufferCount = 6u;
				pdesc.PushConstantSize   = 0u;
				pdesc.ColorTargetCount   = 4u;
				pdesc.Blend              = NVR_EXT_BLEND_NONE;
				pdesc.pDebugName         = "GpuGrassCard Pipeline";
				grassOk = SUCCEEDED(sBindless->CreateBindlessPipeline(&pdesc, &sGrassDrawPipe)) && sGrassDrawPipe;
			}
		}
		if (grassOk && DxvkCompute::Info().ExtVersionMinor >= 7u) {
			std::vector<char> shVsWords, shFsWords;
			if (DxvkCompute::LoadSpirv("GpuGrassCardShadow.vert", shVsWords) &&
				DxvkCompute::LoadSpirv("GpuGrassCardShadow.frag", shFsWords)) {
				NVR_EXT_BINDLESS_PIPELINE_DESC pdesc = {};
				pdesc.pVertexSpirv       = shVsWords.data();
				pdesc.VertexSpirvSize    = (UINT)shVsWords.size();
				pdesc.pFragmentSpirv     = shFsWords.data();
				pdesc.FragmentSpirvSize  = (UINT)shFsWords.size();
				pdesc.StorageBufferCount = 5u;
				pdesc.PushConstantSize   = sizeof(GrassShadowPushData);
				pdesc.ColorTargetCount   = 1u;
				pdesc.Blend              = NVR_EXT_BLEND_MIN;
				pdesc.pDebugName         = "GpuGrassCardShadow Pipeline";
				if (FAILED(sBindless->CreateBindlessPipeline(&pdesc, &sGrassShadowPipe)))
					sGrassShadowPipe = nullptr;
			}
		}
		if (!grassOk) {
			DxvkCompute::Drop(sGrassShadowPipe);
			DxvkCompute::Drop(sGrassDrawPipe);
			DxvkCompute::Drop(sGrassTerrainPipe);
			DxvkCompute::Drop(sGrassCullPipe);
			DxvkCompute::Drop(sGrassCountRb);
			DxvkCompute::Drop(sGrassChunkBuf);
			DxvkCompute::Drop(sGrassTerrainBuf);
			DxvkCompute::Drop(sGrassCountBuf);
			DxvkCompute::Drop(sGrassIndBuf);
			DxvkCompute::Drop(sGrassVisBuf);
			DxvkCompute::Drop(sGrassTuftBuf);
			DxvkCompute::Drop(sGrassBatchBuf);
			DxvkCompute::Drop(sGrassFrameBuf);
			Logger::Log("[WARNING] GpuDrivenWorld: lazy GPU vanilla grass buffers/pipelines failed to init; leaving grass on D3D9");
			return false;
		}
		sGrassReady = true;
		Logger::Log("UNOFFICIAL GpuDrivenWorld: lazy-initialized GPU grass (grassShadow=%s, 1D chunk table)", sGrassShadowPipe ? "ready" : "off");
		return true;
	}

	// GDW-12: Lazy SpeedTree leaf buffers/pipeline (~14.7 MiB VRAM) allocated only on first leaf pass.
	bool EnsureLeafInitialized() {
		if (sLeafReady) return true;
		if (sLeafInitAttempted || !sReady || !sBindless) return false;
		sLeafInitAttempted = true;
		ID3D9NvrExt* ext = DxvkCompute::Extension();
		if (!ext) return false;

		bool leafOk = true;
		auto allocLeafBuf = [&](ID3D9NvrExtBuffer*& outBuf, UINT bytes, UINT usage, const char* name) {
			if (!leafOk) return;
			NVR_EXT_BUFFER_DESC bd = { bytes, usage, name };
			if (FAILED(ext->CreateBuffer(&bd, &outBuf)) || !outBuf) {
				leafOk = false;
				outBuf = nullptr;
			}
		};
		allocLeafBuf(sLeafFrameBuf, (UINT)sizeof(GpuLeafFrame),                               NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "GpuLeaf Frame");
		allocLeafBuf(sLeafInstBuf,  kMaxLeafInstances * (UINT)sizeof(GpuLeafInstance),        NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "GpuLeaf Instances");
		allocLeafBuf(sLeafVertBuf,  kMaxLeafVerts * (UINT)sizeof(GpuLeafVertex),              NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "GpuLeaf Vertices");
		allocLeafBuf(sLeafIdxBuf,   kMaxLeafIndices * (UINT)sizeof(UInt32),                   NVR_EXT_BUFFER_INDEX   | NVR_EXT_BUFFER_TRANSFER_DST, "GpuLeaf Indices");
		allocLeafBuf(sLeafDataBuf,  kMaxLeafDataVec4 * 16u,                                   NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "GpuLeaf Data");
		allocLeafBuf(sLeafIndBuf,   kMaxLeafInstances * (UINT)sizeof(DrawIndexedIndirectCmd), NVR_EXT_BUFFER_INDIRECT | NVR_EXT_BUFFER_TRANSFER_DST, "GpuLeaf Indirect");
		allocLeafBuf(sLeafCountBuf, 16u,                                                      NVR_EXT_BUFFER_INDIRECT | NVR_EXT_BUFFER_TRANSFER_DST, "GpuLeaf Count");
		if (leafOk) {
			std::vector<char> lvs, lfs;
			leafOk = DxvkCompute::LoadSpirv("GpuLeaf.vert", lvs) && DxvkCompute::LoadSpirv("GpuLeaf.frag", lfs);
			if (leafOk) {
				NVR_EXT_BINDLESS_PIPELINE_DESC lp = {};
				lp.pVertexSpirv       = lvs.data();
				lp.VertexSpirvSize    = (UINT)lvs.size();
				lp.pFragmentSpirv     = lfs.data();
				lp.FragmentSpirvSize  = (UINT)lfs.size();
				lp.StorageBufferCount = 4u;
				lp.PushConstantSize   = 0u;
				lp.ColorTargetCount   = 4u;
				lp.Blend              = NVR_EXT_BLEND_NONE;
				lp.pDebugName         = "GpuLeaf Pipeline";
				leafOk = SUCCEEDED(sBindless->CreateBindlessPipeline(&lp, &sLeafDrawPipe)) && sLeafDrawPipe;
			}
		}
		if (!leafOk) {
			DxvkCompute::Drop(sLeafDrawPipe);
			DxvkCompute::Drop(sLeafCountBuf);
			DxvkCompute::Drop(sLeafIndBuf);
			DxvkCompute::Drop(sLeafDataBuf);
			DxvkCompute::Drop(sLeafIdxBuf);
			DxvkCompute::Drop(sLeafVertBuf);
			DxvkCompute::Drop(sLeafInstBuf);
			DxvkCompute::Drop(sLeafFrameBuf);
			Logger::Log("[WARNING] GpuDrivenWorld: lazy GPU SpeedTree leaf pipeline failed to init; leaving leaves on D3D9");
			return false;
		}
		sLeafReady = true;
		Logger::Log("UNOFFICIAL GpuDrivenWorld: lazy-initialized GPU SpeedTree leaves");
		return true;
	}

	bool ExtractVertexLayout(const NiGeometryBufferData* data, VertLayout& out) {
		out = {};
		if (data->VertexDeclaration) {
			D3DVERTEXELEMENT9 elems[32];
			UINT count = 0;
			if (FAILED(data->VertexDeclaration->GetDeclaration(nullptr, &count)) || count == 0 || count > 32)
				return false;
			if (FAILED(data->VertexDeclaration->GetDeclaration(elems, &count)))
				return false;
			for (UINT i = 0; i < count && elems[i].Stream != 0xFF; i++) {
				const D3DVERTEXELEMENT9& e = elems[i];
				if (e.Usage == D3DDECLUSAGE_POSITION && e.UsageIndex == 0 && out.pos.stream < 0)
					out.pos = { (int)e.Stream, e.Offset, e.Type };
				else if (e.Usage == D3DDECLUSAGE_NORMAL && e.UsageIndex == 0 && out.norm.stream < 0)
					out.norm = { (int)e.Stream, e.Offset, e.Type };
				else if (e.Usage == D3DDECLUSAGE_TANGENT && e.UsageIndex == 0 && out.tan.stream < 0)
					out.tan = { (int)e.Stream, e.Offset, e.Type };
				else if (e.Usage == D3DDECLUSAGE_TEXCOORD && e.UsageIndex == 0 && out.uv.stream < 0)
					out.uv = { (int)e.Stream, e.Offset, e.Type };
				else if (e.Usage == D3DDECLUSAGE_TEXCOORD && e.UsageIndex == 1 && out.uv1.stream < 0)
					out.uv1 = { (int)e.Stream, e.Offset, e.Type };
				else if (e.Usage == D3DDECLUSAGE_COLOR && e.UsageIndex == 0 && out.col.stream < 0)
					out.col = { (int)e.Stream, e.Offset, e.Type };
				else if (e.Usage == D3DDECLUSAGE_BLENDINDICES && e.UsageIndex == 0 && out.blendIdx.stream < 0)
					out.blendIdx = { (int)e.Stream, e.Offset, e.Type };
				else if (e.Usage == D3DDECLUSAGE_BLENDWEIGHT && e.UsageIndex == 0 && out.blendWt.stream < 0)
					out.blendWt = { (int)e.Stream, e.Offset, e.Type };
			}
			return out.pos.stream >= 0;
		}

		if (data->FVF && (data->FVF & D3DFVF_POSITION_MASK) == D3DFVF_XYZ) {
			UINT off = 12u;
			out.pos = { 0, 0, D3DDECLTYPE_FLOAT3 };
			if (data->FVF & D3DFVF_NORMAL)   { out.norm = { 0, off, D3DDECLTYPE_FLOAT3 }; off += 12u; }
			if (data->FVF & D3DFVF_PSIZE)    { off += 4u; }
			if (data->FVF & D3DFVF_DIFFUSE)  { out.col  = { 0, off, D3DDECLTYPE_D3DCOLOR }; off += 4u; }
			if (data->FVF & D3DFVF_SPECULAR) { off += 4u; }
			const UInt32 texCnt = (data->FVF & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT;
			if (texCnt >= 1u) out.uv  = { 0, off, D3DDECLTYPE_FLOAT2 };
			if (texCnt >= 2u) out.uv1 = { 0, off + 8u, D3DDECLTYPE_FLOAT2 };
			return true;
		}
		return false;
	}

	bool DecodeFloatN(const UInt8* ptr, BYTE type, int n, float* out) {
		switch (type) {
		case D3DDECLTYPE_FLOAT1:
		case D3DDECLTYPE_FLOAT2:
		case D3DDECLTYPE_FLOAT3:
		case D3DDECLTYPE_FLOAT4: {
			const int avail = (int)(type - D3DDECLTYPE_FLOAT1 + 1);
			if (avail < n) return false;
			memcpy(out, ptr, n * sizeof(float));
			return true;
		}
		case D3DDECLTYPE_FLOAT16_2:
			if (n > 2) return false;
			D3DXFloat16To32Array(out, (const D3DXFLOAT16*)ptr, n);
			return true;
		case D3DDECLTYPE_FLOAT16_4:
			if (n > 4) return false;
			D3DXFloat16To32Array(out, (const D3DXFLOAT16*)ptr, n);
			return true;
		case D3DDECLTYPE_UBYTE4N: {
			const UInt8* b = ptr;
			for (int i = 0; i < n; i++) out[i] = (float)b[i] / 255.0f;
			return true;
		}
		case D3DDECLTYPE_SHORT4N: {
			const SInt16* s = (const SInt16*)ptr;
			for (int i = 0; i < n; i++) out[i] = (std::max)(-1.0f, (float)s[i] / 32767.0f);
			return true;
		}
		case D3DDECLTYPE_SHORT2N: {
			if (n > 2) return false;
			const SInt16* s = (const SInt16*)ptr;
			for (int i = 0; i < n; i++) out[i] = (std::max)(-1.0f, (float)s[i] / 32767.0f);
			return true;
		}
		case D3DDECLTYPE_UDEC3: {
			if (n <= 0 || n > 3) return false;
			const UInt32 w = *(const UInt32*)ptr;
			const float tmp[3] = {
				(float)(w & 0x3FFu),
				(float)((w >> 10u) & 0x3FFu),
				(float)((w >> 20u) & 0x3FFu),
			};
			memcpy(out, tmp, (size_t)n * sizeof(float));
			return true;
		}
		case D3DDECLTYPE_DEC3N: {
			if (n <= 0 || n > 3) return false;
			const UInt32 w = *(const UInt32*)ptr;
			auto s10 = [](UInt32 v) -> float {
				const SInt32 sv = (v & 0x200u) ? (SInt32)(v | ~0x3FFu) : (SInt32)(v & 0x3FFu);
				return (std::max)(-1.0f, (float)sv / 511.0f);
			};
			const float tmp[3] = { s10(w), s10(w >> 10u), s10(w >> 20u) };
			memcpy(out, tmp, (size_t)n * sizeof(float));
			return true;
		}
		case D3DDECLTYPE_D3DCOLOR: {
			if (n <= 0 || n > 4) return false;
			const UInt32 c = *(const UInt32*)ptr;
			const float tmp[4] = {
				(float)((c >> 16u) & 0xFFu) / 255.0f,
				(float)((c >> 8u)  & 0xFFu) / 255.0f,
				(float)(c          & 0xFFu) / 255.0f,
				(float)((c >> 24u) & 0xFFu) / 255.0f,
			};
			memcpy(out, tmp, (size_t)n * sizeof(float));
			return true;
		}
		default:
			return false;
		}
	}

	UInt32 DecodeColor32(const UInt8* ptr, BYTE type) {
		if (type == D3DDECLTYPE_D3DCOLOR) {
			return *(const UInt32*)ptr;
		}
		float c[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
		if (!DecodeFloatN(ptr, type, 4, c)) {
			if (!DecodeFloatN(ptr, type, 3, c)) return 0xFFFFFFFFu;
		}
		auto to8 = [](float x) -> UInt32 {
			return (UInt32)std::clamp((int)(x * 255.0f + 0.5f), 0, 255);
		};
		return (to8(c[3]) << 24u) | (to8(c[0]) << 16u) | (to8(c[1]) << 8u) | to8(c[2]);
	}

	int DeclTypeComponents(BYTE type) {
		switch (type) {
		case D3DDECLTYPE_FLOAT1:    return 1;
		case D3DDECLTYPE_FLOAT2:
		case D3DDECLTYPE_FLOAT16_2:
		case D3DDECLTYPE_SHORT2N:   return 2;
		case D3DDECLTYPE_FLOAT3:
		case D3DDECLTYPE_UDEC3:
		case D3DDECLTYPE_DEC3N:     return 3;
		case D3DDECLTYPE_FLOAT4:
		case D3DDECLTYPE_FLOAT16_4:
		case D3DDECLTYPE_UBYTE4N:
		case D3DDECLTYPE_SHORT4N:
		case D3DDECLTYPE_D3DCOLOR:  return 4;
		default:                    return 0;
		}
	}

	UINT DeclTypeBytes(BYTE type) {
		switch (type) {
		case D3DDECLTYPE_FLOAT1:    return 4u;
		case D3DDECLTYPE_FLOAT2:    return 8u;
		case D3DDECLTYPE_FLOAT3:    return 12u;
		case D3DDECLTYPE_FLOAT4:    return 16u;
		case D3DDECLTYPE_D3DCOLOR:
		case D3DDECLTYPE_UBYTE4:
		case D3DDECLTYPE_SHORT2:
		case D3DDECLTYPE_UBYTE4N:
		case D3DDECLTYPE_SHORT2N:
		case D3DDECLTYPE_USHORT2N:
		case D3DDECLTYPE_UDEC3:
		case D3DDECLTYPE_DEC3N:
		case D3DDECLTYPE_FLOAT16_2: return 4u;
		case D3DDECLTYPE_SHORT4:
		case D3DDECLTYPE_SHORT4N:
		case D3DDECLTYPE_USHORT4N:
		case D3DDECLTYPE_FLOAT16_4: return 8u;
		default:                    return 0u;
		}
	}

	UInt64 ComputeMeshExtraHash(const NiGeometryBufferData* data, bool isSkinned, UInt32 maxBones, UInt32 bpv) {
		UInt64 h = 14695981039346656037ull;
		auto mix = [&](UInt64 v) { h = (h ^ v) * 1099511628211ull; };
		const UInt32 sc = (std::min<UInt32>)(data->StreamCount, 4u);
		for (UInt32 s = 1u; s < sc; s++) {
			const void* vb = (data->VBChip && data->VBChip[s]) ? (const void*)data->VBChip[s]->VB : nullptr;
			mix((uintptr_t)vb);
			mix(data->VertexStride ? (UInt64)data->VertexStride[s] : 0ull);
		}
		if (isSkinned) mix(((UInt64)maxBones << 8u) | (UInt64)(bpv & 0xFFu));
		return h;
	}

	const CachedMesh* GetOrUploadMesh(const NiGeometryBufferData* data, bool isSkinned, UInt32 maxBones, UInt32 bonesPerVert, UInt32& budgetMeshes, UInt32& budgetBytes, bool isMainPass = true, bool allowUpload = true) {
		if (!data || !data->VertCount || !data->TriCount || !data->IB || !data->VBChip || !data->VertexStride || !data->StreamCount)
			return nullptr;
		if (!data->VBChip[0] || !data->VBChip[0]->VB)
			return nullptr;
		if (data->PrimitiveType != D3DPT_TRIANGLELIST && data->PrimitiveType != D3DPT_TRIANGLESTRIP)
			return nullptr;

		const UInt32 bpv = isSkinned ? std::clamp<UInt32>(bonesPerVert ? bonesPerVert : 4u, 1u, 4u) : 0u;
		const IDirect3DVertexBuffer9* vb0 = data->VBChip[0]->VB;
		const UInt8 isSkinnedByte = (UInt8)(isSkinned ? 1u : 0u);
		const bool singleStream = (data->StreamCount <= 1u);
		MeshFrontSlot* fslot = nullptr;
		if (singleStream) {
			fslot = &sMeshFrontCache[HashPtr32(data) & 8191u];
			if (fslot->gen == sMeshFrontGen && fslot->data == data && fslot->vb0 == vb0 && fslot->ib == data->IB &&
				fslot->vertCount == data->VertCount && fslot->triCount == data->TriCount &&
				fslot->baseVertexIndex == data->BaseVertexIndex && fslot->isSkinned == isSkinnedByte &&
				(!isSkinned || (fslot->maxBones == maxBones && fslot->bpv == (UInt8)bpv)) &&
				fslot->mesh) {
				fslot->mesh->lastUsedFrame = sInnerFrameSeq;
				if (isMainPass) fslot->mesh->lastMainFrame = sInnerFrameSeq;
				return fslot->mesh;
			}
		}
		const MeshKey key = { data, vb0, data->IB, data->VertCount, data->TriCount, data->BaseVertexIndex, isSkinnedByte, ComputeMeshExtraHash(data, isSkinned, maxBones, bpv) };
		auto it = sMeshCache.find(key);
		if (it != sMeshCache.end()) {
			if (it->second.indexCount) {
				it->second.lastUsedFrame = sInnerFrameSeq;
				if (isMainPass) it->second.lastMainFrame = sInnerFrameSeq;
				if (fslot) {
					*fslot = { data, vb0, data->IB, &it->second, data->VertCount, data->TriCount, data->BaseVertexIndex, isSkinned ? maxBones : 0u, sMeshFrontGen, isSkinnedByte, (UInt8)bpv };
				}
				return &it->second;
			}
			return nullptr;
		}

		// Budget and capacity check before locking any D3D9 buffer
		if (!allowUpload || budgetMeshes >= kMeshBudgetCount || budgetBytes >= kMeshBudgetBytes)
			return nullptr;
		if ((kMaxVertices - sVertAlloc.used) < data->VertCount || (kMaxIndices - sIdxAlloc.used) < data->TriCount * 3u) {
			sGeomPoolHitFull = true;
			return nullptr;
		}

		auto failMesh = [&]() -> const CachedMesh* {
			CachedMesh fail = {};
			fail.lastUsedFrame = sInnerFrameSeq;
			fail.lastMainFrame = sInnerFrameSeq;
			sMeshCache.emplace(key, fail);
			return nullptr;
		};

		VertLayout vl;
		if (!ExtractVertexLayout(data, vl))
			return failMesh();

		auto validElem = [&](const VertElem& e) -> bool {
			return e.stream >= 0 && (UInt32)e.stream < data->StreamCount && data->VBChip[e.stream] && data->VBChip[e.stream]->VB;
		};
		if (!validElem(vl.pos)) return failMesh();

		int wtAvail = 0;
		if (isSkinned) {
			if (!maxBones || maxBones > 256u) return failMesh();
			if (!validElem(vl.blendIdx)) return failMesh();
			if (vl.blendIdx.type != D3DDECLTYPE_D3DCOLOR && vl.blendIdx.type != D3DDECLTYPE_UBYTE4) return failMesh();
			if (bpv > 1u) {
				if (!validElem(vl.blendWt)) return failMesh();
				wtAvail = DeclTypeComponents(vl.blendWt.type);
				if (wtAvail <= 0) return failMesh();
			}
		}

		// Lock required unique streams
		struct StreamLock {
			IDirect3DVertexBuffer9* vb = nullptr;
			const UInt8* base = nullptr;
			UInt32 stride = 0;
			bool locked = false;
			~StreamLock() { if (locked && vb) vb->Unlock(); }
		};
		StreamLock locks[4] = {};
		bool sawDynamic = false;
		const UInt32 streamCap = (std::min<UInt32>)(data->StreamCount, 4u);
		auto ensureStream = [&](const VertElem& e) -> bool {
			if (e.stream < 0) return true;
			if ((UInt32)e.stream >= streamCap || !validElem(e)) return false;
			const UINT elemBytes = DeclTypeBytes(e.type);
			if (!elemBytes) return false;
			StreamLock& sl = locks[e.stream];
			if (!sl.locked) {
				sl.vb = data->VBChip[e.stream]->VB;
				sl.stride = data->VertexStride[e.stream];
				if (!sl.stride) return false;
				D3DVERTEXBUFFER_DESC vbd = {};
				if (FAILED(sl.vb->GetDesc(&vbd))) return false;
				// CPU-morphed / dynamic vertex buffers (e.g. FaceGen lip-sync, mouth, teeth, eyebrows) must stay on D3D9.
				if ((vbd.Usage & D3DUSAGE_DYNAMIC) != 0u) {
					sawDynamic = true;
					return false;
				}
				const uint64_t startByte = (uint64_t)data->BaseVertexIndex * sl.stride;
				const uint64_t lockBytes = (uint64_t)data->VertCount * sl.stride;
				if (!lockBytes || startByte > 0xFFFFFFFFull || lockBytes > 0xFFFFFFFFull || (startByte + lockBytes) > vbd.Size)
					return false;
				void* bits = nullptr;
				if (FAILED(sl.vb->Lock((UINT)startByte, (UINT)lockBytes, &bits, D3DLOCK_READONLY)) || !bits) return false;
				sl.base = (const UInt8*)bits;
				sl.locked = true;
			}
			if ((uint64_t)e.offset + elemBytes > sl.stride) return false;
			return true;
		};

		if (!ensureStream(vl.pos)) return sawDynamic ? failMesh() : nullptr;
		if (isSkinned) {
			if (!ensureStream(vl.blendIdx)) return sawDynamic ? failMesh() : nullptr;
			if (bpv > 1u && !ensureStream(vl.blendWt)) return sawDynamic ? failMesh() : nullptr;
		}
		if (vl.norm.stream >= 0 && !ensureStream(vl.norm)) return sawDynamic ? failMesh() : nullptr;
		if (vl.tan.stream  >= 0 && !ensureStream(vl.tan))  return sawDynamic ? failMesh() : nullptr;
		if (vl.uv.stream   >= 0 && !ensureStream(vl.uv))   return sawDynamic ? failMesh() : nullptr;
		if (vl.col.stream  >= 0 && !ensureStream(vl.col))  return sawDynamic ? failMesh() : nullptr;

		// Build vertices and compute tight object-space AABB
		const UInt32 vc = data->VertCount;
		sTmpVerts.resize(vc);
		float bmin[3] = { FLT_MAX, FLT_MAX, FLT_MAX };
		float bmax[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
		const bool hasNorm = vl.norm.stream >= 0;
		const bool hasTan  = vl.tan.stream >= 0;
		const bool hasUv   = vl.uv.stream >= 0;
		const bool hasCol  = vl.col.stream >= 0;

		for (UInt32 v = 0; v < vc; v++) {
			float pos[3] = {};
			const UInt8* pPtr = locks[vl.pos.stream].base + v * locks[vl.pos.stream].stride + vl.pos.offset;
			if (!DecodeFloatN(pPtr, vl.pos.type, 3, pos)) return failMesh();
			for (int k = 0; k < 3; k++) {
				bmin[k] = (std::min)(bmin[k], pos[k]);
				bmax[k] = (std::max)(bmax[k], pos[k]);
			}

			float uv[2] = { 0.0f, 0.0f };
			if (hasUv) {
				const UInt8* uPtr = locks[vl.uv.stream].base + v * locks[vl.uv.stream].stride + vl.uv.offset;
				if (!DecodeFloatN(uPtr, vl.uv.type, 2, uv)) { uv[0] = uv[1] = 0.0f; }
			}

			float nrm[3] = { 0.0f, 0.0f, 0.0f };
			if (hasNorm) {
				const UInt8* nPtr = locks[vl.norm.stream].base + v * locks[vl.norm.stream].stride + vl.norm.offset;
				if (!DecodeFloatN(nPtr, vl.norm.type, 3, nrm)) { nrm[0] = nrm[1] = nrm[2] = 0.0f; }
			}

			float tan[3] = { 0.0f, 0.0f, 0.0f };
			float tanOk = 0.0f;
			if (hasTan) {
				const UInt8* tPtr = locks[vl.tan.stream].base + v * locks[vl.tan.stream].stride + vl.tan.offset;
				if (DecodeFloatN(tPtr, vl.tan.type, 3, tan)) tanOk = 1.0f;
			}

			const UInt32 col = hasCol
				? DecodeColor32(locks[vl.col.stream].base + v * locks[vl.col.stream].stride + vl.col.offset, vl.col.type)
				: 0xFFFFFFFFu;

			UInt32 packedIdx = 0u;
			UInt32 packedWt  = 0u;
			if (isSkinned) {
				// Both D3DCOLOR (swizzled in shader via .zyxw) and UBYTE4 keep byte k aligned with weight k in memory
				const UInt8* biPtr = locks[vl.blendIdx.stream].base + v * locks[vl.blendIdx.stream].stride + vl.blendIdx.offset;
				UInt8 bi[4] = { biPtr[0], biPtr[1], biPtr[2], biPtr[3] };
				float bw[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
				if (bpv <= 1u) {
					bw[0] = 1.0f;
				} else {
					const UInt8* bwPtr = locks[vl.blendWt.stream].base + v * locks[vl.blendWt.stream].stride + vl.blendWt.offset;
					const int readN = (std::min)(wtAvail, (int)bpv);
					if (!DecodeFloatN(bwPtr, vl.blendWt.type, readN, bw)) return failMesh();
					if (wtAvail < 4 && (int)bpv > wtAvail) {
						float explicitSum = 0.0f;
						for (int k = 0; k < wtAvail; k++) explicitSum += bw[k];
						bw[wtAvail] = (std::max)(0.0f, 1.0f - explicitSum);
					}
				}
				float wSum = 0.0f;
				for (UInt32 k = 0; k < 4u; k++) {
					bw[k] = (k < bpv && bw[k] > 0.0f) ? bw[k] : 0.0f;
					wSum += bw[k];
				}
				if (wSum > 1.0e-6f) {
					const float invW = 1.0f / wSum;
					for (UInt32 k = 0; k < 4u; k++) bw[k] *= invW;
				} else {
					bw[0] = 1.0f; bw[1] = bw[2] = bw[3] = 0.0f;
				}
				UInt32 wBytes[4] = {};
				for (UInt32 k = 0; k < 4u; k++) {
					if (bw[k] > 0.0f) {
						if ((UInt32)bi[k] >= maxBones) return failMesh();
					} else {
						bi[k] = 0u;
					}
					wBytes[k] = (UInt32)std::clamp((int)(bw[k] * 255.0f + 0.5f), 0, 255);
				}
				packedIdx = (UInt32)bi[0] | ((UInt32)bi[1] << 8u) | ((UInt32)bi[2] << 16u) | ((UInt32)bi[3] << 24u);
				packedWt  = wBytes[0] | (wBytes[1] << 8u) | (wBytes[2] << 16u) | (wBytes[3] << 24u);
			}

			GpuWorldVertex& dst = sTmpVerts[v];
			dst.px       = pos[0]; dst.py = pos[1]; dst.pz = pos[2];
			dst.u        = uv[0];  dst.v  = uv[1];
			dst.normOct  = PackOctSnorm2x16(nrm[0], nrm[1], nrm[2]);
			dst.tanSnorm = PackSnorm4x8(tan[0], tan[1], tan[2], tanOk);
			dst.color    = col;
			dst.boneIdx  = packedIdx;
			dst.boneWt   = packedWt;
		}

		// Extract and unwind indices
		D3DINDEXBUFFER_DESC ibd = {};
		if (FAILED(data->IB->GetDesc(&ibd))) return nullptr;
		const bool is32 = (ibd.Format == D3DFMT_INDEX32);
		const UInt32 elemSize = is32 ? 4u : 2u;

		void* ibBits = nullptr;
		if (FAILED(data->IB->Lock(0, 0, &ibBits, D3DLOCK_READONLY)) || !ibBits)
			return nullptr;

		auto readIdx = [&](UInt32 idxPos) -> UInt32 {
			return is32 ? ((const UInt32*)ibBits)[idxPos] : (UInt32)((const UInt16*)ibBits)[idxPos];
		};

		sTmpIndices.clear();
		bool rangeBad = false;
		const UInt32 maxIbElems = ibd.Size / elemSize;

		if (data->PrimitiveType == D3DPT_TRIANGLELIST) {
			const UInt32 needed = data->TriCount * 3u;
			if (needed > maxIbElems) rangeBad = true;
			else {
				sTmpIndices.reserve(needed);
				for (UInt32 i = 0; i < data->TriCount; i++) {
					const UInt32 a = readIdx(i * 3u + 0u);
					const UInt32 b = readIdx(i * 3u + 1u);
					const UInt32 c = readIdx(i * 3u + 2u);
					if (a >= vc || b >= vc || c >= vc) { rangeBad = true; break; }
					if (a == b || b == c || a == c) continue;
					sTmpIndices.push_back(a);
					sTmpIndices.push_back(b);
					sTmpIndices.push_back(c);
				}
			}
		} else {
			UInt32 start = 0;
			const UInt32 numStrips = data->NumArrays ? data->NumArrays : 1u;
			for (UInt32 s = 0; s < numStrips && !rangeBad; s++) {
				const UInt32 len = data->ArrayLengths ? data->ArrayLengths[s] : (data->TriCount + 2u);
				if (start + len > maxIbElems) { rangeBad = true; break; }
				for (UInt32 j = 0; j + 2u < len; j++) {
					UInt32 a = readIdx(start + j + 0u);
					UInt32 b = readIdx(start + j + 1u);
					UInt32 c = readIdx(start + j + 2u);
					if (a >= vc || b >= vc || c >= vc) { rangeBad = true; break; }
					if (a == b || b == c || a == c) continue;
					if (j & 1u) std::swap(b, c);
					sTmpIndices.push_back(a);
					sTmpIndices.push_back(b);
					sTmpIndices.push_back(c);
				}
				start += len;
			}
		}
		data->IB->Unlock();

		if (rangeBad || sTmpIndices.empty()) return failMesh();

		const UInt32 ic = (UInt32)sTmpIndices.size();
		UInt32 vOff = 0u, iOff = 0u;
		if (!sVertAlloc.Alloc(vc, vOff)) {
			sGeomPoolHitFull = true;
			return nullptr;
		}
		if (!sIdxAlloc.Alloc(ic, iOff)) {
			sVertAlloc.Free(vOff, vc);
			sGeomPoolHitFull = true;
			return nullptr;
		}

		ID3D9NvrExt* ext = DxvkCompute::Extension();
		const UInt32 vBytes = vc * (UINT)sizeof(GpuWorldVertex);
		const UInt32 iBytes = ic * (UINT)sizeof(UInt32);
		if (!UploadBufferChunked(ext, sVertexBuf, vOff * sizeof(GpuWorldVertex), sTmpVerts.data(), vBytes) ||
			!UploadBufferChunked(ext, sIndexBuf, iOff * sizeof(UInt32), sTmpIndices.data(), iBytes)) {
			sVertAlloc.Free(vOff, vc);
			sIdxAlloc.Free(iOff, ic);
			return nullptr;
		}

		CachedMesh cm = {};
		cm.firstIndex    = iOff;
		cm.indexCount    = ic;
		cm.vertexOffset  = vOff;
		cm.vertCount     = vc;
		cm.lastUsedFrame = sInnerFrameSeq;
		cm.lastMainFrame = isMainPass ? sInnerFrameSeq : 0u;
		cm.bmin[0] = bmin[0]; cm.bmin[1] = bmin[1]; cm.bmin[2] = bmin[2];
		cm.bmax[0] = bmax[0]; cm.bmax[1] = bmax[1]; cm.bmax[2] = bmax[2];
		cm.hasTangent    = hasTan;

		budgetMeshes++;
		budgetBytes += vBytes + iBytes;

		auto inserted = sMeshCache.emplace(key, cm);
		Stats.cachedMeshes = (unsigned)sMeshCache.size();
		return &inserted.first->second;
	}

	bool HangsOnSkeleton(const NiGeometry* geometry) {
		const NiNode* node = geometry->m_parent;
		for (int depth = 0; node && depth < 32; ++depth, node = node->m_parent) {
			if (node->m_pcName && !_strnicmp(node->m_pcName, "Bip01", 5)) return true;
		}
		return false;
	}

	// Claims Opt (0xFC/0xFD), Lit (0x95..0xC2, 0xFB, 0xFE..0x12B), many-lamp (0xC3..0xD6),
	// light-only AD base passes (0xD7..0xFA), and Lighting30Shader passes (0x17F..0x1BA).
	bool IsClaimablePassId(UInt16 id) {
		return GpuWorldEligibility::IsClaimableWorldPassId(id);
	}

	inline bool FailPass(FallbackReason r) {
		sFallbackCount++;
		sFallbackReasons[r]++;
		return false;
	}

	inline void UpdateLiveTexSlots() {
		sTextureSlots = (UInt32)(sSourceTexSlots.size() + sGrassNormalTexSlots.size());
		Stats.textureSlots = sTextureSlots;
	}

	bool RegisterSourceTexture(NiSourceTexture* tex, UINT& outSlot) {
		outSlot = 0;
		if (!tex || !sBindless) return false;
		if (sFrameTexCache.Find(tex, outSlot)) {
			sTexCacheHits++;
			return outSlot != 0u;
		}
		NiDX9TextureData* rd = tex->GetDX9RendererData();
		IDirect3DBaseTexture9* dTex = rd ? rd->dTexture : nullptr;
		if (!dTex) {
			outSlot = 0;
			sFrameTexCache.Insert(tex, 0u);
			return false;
		}
		auto steady = sSteadyTexSlots.find(dTex);
		if (steady != sSteadyTexSlots.end()) {
			outSlot = steady->second;
			sFrameTexCache.Insert(tex, outSlot);
			sTexCacheHits++;
			return outSlot != 0u;
		}
		sTexRegCalls++;
		const HRESULT hr = sBindless->RegisterTexture(dTex, FALSE, &outSlot);
		if (FAILED(hr) || outSlot == 0u) {
			if (hr == D3DERR_OUTOFVIDEOMEMORY) sBindlessHitFull = true;
			outSlot = 0;
			sFrameTexCache.Insert(tex, 0u);
			return false;
		}
		sFrameTexCache.Insert(tex, outSlot);
		auto oldIt = sSourceTexSlots.find(dTex);
		if (oldIt != sSourceTexSlots.end() && oldIt->second != outSlot) {
			QueueRetireBindlessSlot(oldIt->second);
			Ring0World::InvalidateCellsUsingSlot(oldIt->second);
		}
		sSourceTexSlots[dTex] = outSlot;
		sSteadyTexSlots[dTex] = outSlot;
		UpdateLiveTexSlots();
		return true;
	}

	bool RegisterCubeSourceTexture(NiSourceTexture* tex, UINT& outSlot) {
		outSlot = 0u;
		if (!tex || !sBindless2 || !sBindlessCubeReady) return false;
		NiDX9TextureData* rd = tex->GetDX9RendererData();
		IDirect3DBaseTexture9* dTex = rd ? rd->dTexture : nullptr;
		if (!dTex) return false;
		auto it = sCubeTexSlots.find(dTex);
		if (it != sCubeTexSlots.end()) {
			outSlot = it->second;
			sTexCacheHits++;
			return outSlot != 0u;
		}
		sTexRegCalls++;
		const HRESULT hr = sBindless2->RegisterCubeTexture(dTex, FALSE, &outSlot);
		if (FAILED(hr) || outSlot == 0u) {
			static int sCubeFailLogs = 0;
			if (sCubeFailLogs < 8) {
				sCubeFailLogs++;
				Logger::Log("UNOFFICIAL GpuDrivenWorld: RegisterCubeTexture failed hr=0x%08X slot=%u tex=%s", (unsigned)hr, (unsigned)outSlot, tex->ddsPath1 ? tex->ddsPath1 : "?");
			}
			outSlot = 0u;
			return false;
		}
		sCubeTexSlots[dTex] = outSlot;
		sCubeSlotCount = (UInt32)sCubeTexSlots.size();
		return true;
	}

	bool RegisterRawTexture(IDirect3DTexture9* tex, UINT& outSlot) {
		outSlot = 0;
		if (!tex || !sBindless) return false;
		if (const UINT* cached = sFrameRawTexCache.Find(tex)) {
			outSlot = *cached;
			sTexCacheHits++;
			return outSlot != 0u;
		}
		auto it = sGrassNormalTexSlots.find(tex);
		if (it != sGrassNormalTexSlots.end()) {
			outSlot = it->second;
			sFrameRawTexCache.InsertOrAssign(tex, outSlot);
			sTexCacheHits++;
			return outSlot != 0u;
		}
		sTexRegCalls++;
		const HRESULT hr = sBindless->RegisterTexture(tex, FALSE, &outSlot);
		if (FAILED(hr) || outSlot == 0u) {
			outSlot = 0u;
			if (hr == D3DERR_OUTOFVIDEOMEMORY) sBindlessHitFull = true;
			sFrameRawTexCache.InsertOrAssign(tex, 0u);
			return false;
		}
		sGrassNormalTexSlots.emplace(tex, outSlot);
		sFrameRawTexCache.InsertOrAssign(tex, outSlot);
		UpdateLiveTexSlots();
		return true;
	}

	bool NormalizeGameTextureRelPath(const char* rawPath, std::string& outRel) {
		if (!rawPath || !rawPath[0]) return false;
		outRel.assign(rawPath);
		for (char& c : outRel) c = (c == '/') ? '\\' : (char)tolower((unsigned char)c);
		const size_t dataPos = outRel.find("data\\");
		if (dataPos != std::string::npos) outRel.erase(0, dataPos + 5u);
		while (!outRel.empty() && outRel.front() == '\\') outRel.erase(outRel.begin());
		if (outRel.compare(0, 9, "textures\\") != 0) outRel.insert(0, "textures\\");
		return outRel.size() >= 4u && outRel.compare(outRel.size() - 4u, 4u, ".dds") == 0;
	}

	IDirect3DTexture9* GetOrBuildAlphaCoverageTexture(NiSourceTexture* tex, float alphaRef, bool isGrass, bool* outDeferred = nullptr) {
		if (outDeferred) *outDeferred = false;
		if (!tex || !tex->ddsPath1 || !tex->ddsPath1[0] || !TheRenderManager || !TheRenderManager->device)
			return nullptr;
		const uint8_t cutoffU8 = AlphaCoverageMips::QuantizeCutoff(alphaRef);
		const uint64_t fastKey = ((uint64_t)(uintptr_t)tex << 8u) | (uint64_t)cutoffU8;
		auto fit = sAlphaMipFastCache.find(fastKey);
		if (fit != sAlphaMipFastCache.end() && fit->second.rawPath == tex->ddsPath1)
			return fit->second.tex;

		std::string relPath;
		if (!NormalizeGameTextureRelPath(tex->ddsPath1, relPath)) {
			if (sAlphaMipFastCache.size() < 4096u)
				sAlphaMipFastCache[fastKey] = { std::string(tex->ddsPath1), nullptr };
			return nullptr;
		}
		char keyBuf[320];
		snprintf(keyBuf, sizeof(keyBuf), "%s#%u", relPath.c_str(), (unsigned)cutoffU8);
		const std::string cacheKey(keyBuf);

		auto cit = sAlphaMipByKey.find(cacheKey);
		if (cit != sAlphaMipByKey.end() && cit->second.attempted) {
			if (sAlphaMipFastCache.size() < 4096u)
				sAlphaMipFastCache[fastKey] = { std::string(tex->ddsPath1), cit->second.tex };
			return cit->second.tex;
		}
		if (sAlphaMipByKey.size() >= kMaxAlphaMipCache)
			return nullptr;
		if (sAlphaMipRebuiltThisFrame >= kMaxAlphaMipRebuildsPerFrame) {
			if (outDeferred) *outDeferred = true;
			return nullptr;
		}
		sAlphaMipRebuiltThisFrame++;

		AlphaMipCacheEntry& entry = sAlphaMipByKey[cacheKey];
		entry.attempted = true;
		entry.tex = nullptr;

		// Read raw DDS bytes via FNV's FileFinder::GetFile (0x00AFDF20): handles loose files, MO2 VFS, and BSAs.
		typedef void* (__cdecl* GetFileFn)(const char*, UInt32, UInt32, UInt32);
		typedef UInt32(__cdecl* ReadFn)(void*, void*, UInt32, UInt32*, UInt32);
		std::vector<char> bytes;
		void* file = ((GetFileFn)0x00AFDF20)(relPath.c_str(), 0u, 0x4000u, 2u);
		if (file) {
			UInt32* vtable = *(UInt32**)file;
			if (*(bool*)((UInt8*)file + 0x2C)) {
				const UInt32 size = ThisCall(vtable[10], file);
				if (size > 128u && size < 0x10000000u) {
					bytes.resize(size);
					UInt32 compSize = 1u;
					const UInt32 read = (*(ReadFn*)((UInt8*)file + 0x08))(file, bytes.data(), size, &compSize, 1u);
					if (read != size) bytes.clear();
				}
			}
			ThisCall(vtable[0], file, true);
		}

		if (!bytes.empty()) {
			char why[128] = {};
			DdsTranscode::ToLegacy(bytes, why, sizeof(why));
			const AlphaCoverageMips::RebuildResult res = AlphaCoverageMips::RebuildDdsInPlace(bytes, alphaRef);
			if (res.rebuilt) {
				IDirect3DTexture9* rebuiltTex = nullptr;
				const HRESULT hr = D3DXCreateTextureFromFileInMemoryEx(
					TheRenderManager->device,
					bytes.data(),
					(UINT)bytes.size(),
					D3DX_DEFAULT_NONPOW2,
					D3DX_DEFAULT_NONPOW2,
					D3DX_FROM_FILE,
					0,
					D3DFMT_FROM_FILE,
					D3DPOOL_DEFAULT,
					D3DX_FILTER_NONE,
					D3DX_FILTER_NONE,
					0,
					nullptr,
					nullptr,
					&rebuiltTex);
				if (SUCCEEDED(hr) && rebuiltTex) {
					entry.tex = rebuiltTex;
					sAlphaMipRebuiltCount++;
					if (sAlphaMipLoggedCount < 16u) {
						sAlphaMipLoggedCount++;
						Logger::Log("UNOFFICIAL GpuDrivenWorld: Castano alpha mips rebuilt [%s] %s (%ux%u, cutoff=%u, mips=%u, mip0=%.1f%%, deepest %.1f%% -> %.1f%%)",
							isGrass ? "grass" : "foliage", relPath.c_str(),
							res.width, res.height, (unsigned)res.cutoffU8, res.mipsRebuilt,
							res.mip0Coverage * 100.0f, res.deepestBeforeCov * 100.0f, res.deepestAfterCov * 100.0f);
					}
				} else if (rebuiltTex) {
					rebuiltTex->Release();
				}
			}
		}

		if (sAlphaMipFastCache.size() < 4096u)
			sAlphaMipFastCache[fastKey] = { std::string(tex->ddsPath1), entry.tex };
		return entry.tex;
	}

	bool RegisterAlphaCoverageTexture(NiSourceTexture* tex, float alphaRef, bool isGrass, UINT& outSlot, bool* outDeferred = nullptr) {
		if (IDirect3DTexture9* covTex = GetOrBuildAlphaCoverageTexture(tex, alphaRef, isGrass, outDeferred)) {
			if (RegisterRawTexture(covTex, outSlot))
				return true;
		}
		return RegisterSourceTexture(tex, outSlot);
	}

	const CachedMesh* GetOrUploadGrassTemplateMesh(const NiGeometryData* gd) {
		const NiGeometryBufferData* data = gd ? gd->m_pkBuffData : nullptr;
		if (!gd || !data)
			return nullptr;
		if (data->PrimitiveType != D3DPT_TRIANGLELIST && data->PrimitiveType != D3DPT_TRIANGLESTRIP)
			return nullptr;

		const bool hasGpuVb = data->VertCount && data->TriCount && data->IB &&
			data->VBChip && data->VertexStride && data->StreamCount &&
			data->VBChip[0] && data->VBChip[0]->VB;

		ID3D9NvrExt* ext = DxvkCompute::Extension();
		auto uploadAndCache = [&](const MeshKey& key, UInt32 vc, const float bmin[3], const float bmax[3], bool hasCol) -> const CachedMesh* {
			const UInt32 ic0 = (UInt32)sTmpIndices.size();
			if (!vc || !ic0) return nullptr;

			// Phase 1: Build verbatim UV-stratified connected-component LOD1 & LOD2 once per grass prototype
			const auto lods = GrassCardLod::BuildLod1AndLod2(sTmpVerts.data(), vc, sTmpIndices.data(), ic0);
			const UInt32 vc1 = lods.lod1.valid ? (UInt32)lods.lod1.verts.size() : 0u;
			const UInt32 ic1 = lods.lod1.valid ? (UInt32)lods.lod1.indices.size() : 0u;
			const UInt32 vc2 = lods.lod2.valid ? (UInt32)lods.lod2.verts.size() : 0u;
			const UInt32 ic2 = lods.lod2.valid ? (UInt32)lods.lod2.indices.size() : 0u;

			const UInt32 vcTotal = vc + vc1 + vc2;
			const UInt32 icTotal = ic0 + ic1 + ic2;
			if (vc1 > 0u) {
				sTmpVerts.insert(sTmpVerts.end(), lods.lod1.verts.begin(), lods.lod1.verts.end());
				sTmpIndices.insert(sTmpIndices.end(), lods.lod1.indices.begin(), lods.lod1.indices.end());
			}
			if (vc2 > 0u) {
				sTmpVerts.insert(sTmpVerts.end(), lods.lod2.verts.begin(), lods.lod2.verts.end());
				sTmpIndices.insert(sTmpIndices.end(), lods.lod2.indices.begin(), lods.lod2.indices.end());
			}

			UInt32 vOff = 0u, iOff = 0u;
			if (!sVertAlloc.Alloc(vcTotal, vOff)) {
				sGeomPoolHitFull = true;
				return nullptr;
			}
			if (!sIdxAlloc.Alloc(icTotal, iOff)) {
				sVertAlloc.Free(vOff, vcTotal);
				sGeomPoolHitFull = true;
				return nullptr;
			}
			if (!UploadBufferChunked(ext, sVertexBuf, vOff * (UINT)sizeof(GpuWorldVertex), sTmpVerts.data(), vcTotal * (UINT)sizeof(GpuWorldVertex)) ||
				!UploadBufferChunked(ext, sIndexBuf, iOff * (UINT)sizeof(UInt32), sTmpIndices.data(), icTotal * (UINT)sizeof(UInt32))) {
				sVertAlloc.Free(vOff, vcTotal);
				sIdxAlloc.Free(iOff, icTotal);
				return nullptr;
			}
			CachedMesh cm = {};
			cm.firstIndex       = iOff;
			cm.indexCount       = ic0;
			cm.allocIndexCount  = icTotal;
			cm.vertexOffset     = vOff;
			cm.vertCount        = vcTotal;
			cm.lod1FirstIndex   = ic1 ? (iOff + ic0) : 0u;
			cm.lod1IndexCount   = ic1;
			cm.lod1VertexOffset = ic1 ? (vOff + vc) : 0u;
			cm.lod2FirstIndex   = ic2 ? (iOff + ic0 + ic1) : 0u;
			cm.lod2IndexCount   = ic2;
			cm.lod2VertexOffset = ic2 ? (vOff + vc + vc1) : 0u;
			cm.lastUsedFrame    = sInnerFrameSeq;
			cm.lastMainFrame    = sInnerFrameSeq;
			cm.bmin[0] = bmin[0]; cm.bmin[1] = bmin[1]; cm.bmin[2] = bmin[2];
			cm.bmax[0] = bmax[0]; cm.bmax[1] = bmax[1]; cm.bmax[2] = bmax[2];
			cm.hasTangent       = hasCol;
			cm.pinned           = false;

			static UInt32 sLoggedGrassLods = 0u;
			if (sLoggedGrassLods < 6u && (ic1 > 0u || ic2 > 0u)) {
				sLoggedGrassLods++;
				Logger::Log("UNOFFICIAL GpuDrivenWorld: grass prototype LODs built (LOD0=%u tris -> LOD1=%u tris [w=%.2f] -> LOD2=%u tris [w=%.2f])",
					ic0 / 3u, ic1 / 3u, lods.lod1.horizWiden, ic2 / 3u, lods.lod2.horizWiden);
			}

			auto inserted = sMeshCache.emplace(key, cm);
			Stats.cachedMeshes = (unsigned)sMeshCache.size();
			return &inserted.first->second;
		};

		if (hasGpuVb) {
			const MeshKey key = {
				data,
				data->VBChip[0]->VB,
				data->IB,
				gd->m_usVertices,
				0u,
				data->BaseVertexIndex,
				2u,
				ComputeMeshExtraHash(data, false, 0u, 0u)
			};
			auto it = sMeshCache.find(key);
			if (it != sMeshCache.end()) {
				it->second.lastUsedFrame = sInnerFrameSeq;
				it->second.lastMainFrame = sInnerFrameSeq;
				return &it->second;
			}

			VertLayout vl;
			if (ExtractVertexLayout(data, vl)) {
				auto validElem = [&](const VertElem& e) -> bool {
					return e.stream >= 0 && (UInt32)e.stream < data->StreamCount && data->VBChip && data->VBChip[e.stream] && data->VBChip[e.stream]->VB;
				};
				if (validElem(vl.pos) && validElem(vl.uv1)) {
					struct StreamLock {
						IDirect3DVertexBuffer9* vb = nullptr;
						const UInt8* base = nullptr;
						UInt32 stride = 0;
						bool locked = false;
						~StreamLock() { if (locked && vb) vb->Unlock(); }
					};
					StreamLock locks[4] = {};
					const UInt32 streamCap = (std::min<UInt32>)(data->StreamCount, 4u);
					auto ensureStream = [&](const VertElem& e) -> bool {
						if (e.stream < 0) return true;
						if ((UInt32)e.stream >= streamCap || !validElem(e)) return false;
						const UINT elemBytes = DeclTypeBytes(e.type);
						if (!elemBytes) return false;
						StreamLock& sl = locks[e.stream];
						if (!sl.locked) {
							sl.vb = data->VBChip[e.stream]->VB;
							sl.stride = data->VertexStride[e.stream];
							if (!sl.stride) return false;
							D3DVERTEXBUFFER_DESC vbd = {};
							if (FAILED(sl.vb->GetDesc(&vbd))) return false;
							const uint64_t startByte = (uint64_t)data->BaseVertexIndex * sl.stride;
							const uint64_t lockBytes = (uint64_t)data->VertCount * sl.stride;
							if (!lockBytes || startByte > 0xFFFFFFFFull || lockBytes > 0xFFFFFFFFull || (startByte + lockBytes) > vbd.Size)
								return false;
							void* bits = nullptr;
							if (FAILED(sl.vb->Lock((UINT)startByte, (UINT)lockBytes, &bits, D3DLOCK_READONLY)) || !bits) return false;
							sl.base = (const UInt8*)bits;
							sl.locked = true;
						}
						if ((uint64_t)e.offset + elemBytes > sl.stride) return false;
						return true;
					};

					if (ensureStream(vl.pos) && ensureStream(vl.uv1)) {
						const bool normStreamOk = (vl.norm.stream < 0) || ensureStream(vl.norm);
						const bool uvStreamOk   = (vl.uv.stream   < 0) || ensureStream(vl.uv);
						const bool colStreamOk  = (vl.col.stream  < 0) || ensureStream(vl.col);
						if (!normStreamOk || !uvStreamOk || !colStreamOk) return nullptr;

						const UInt32 totalVc = data->VertCount;
						std::vector<SInt32> oldToNew(totalVc, -1);
						sTmpVerts.clear();
						float bmin[3] = { FLT_MAX, FLT_MAX, FLT_MAX };
						float bmax[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
						const bool hasNorm = vl.norm.stream >= 0;
						const bool hasUv   = vl.uv.stream >= 0;
						const bool hasCol  = vl.col.stream >= 0;

						bool vertOk = true;
						for (UInt32 v = 0; v < totalVc; v++) {
							float uv1 = -1.0f;
							const UInt8* u1Ptr = locks[vl.uv1.stream].base + v * locks[vl.uv1.stream].stride + vl.uv1.offset;
							if (!DecodeFloatN(u1Ptr, vl.uv1.type, 1, &uv1)) { vertOk = false; break; }
							if (uv1 >= 0.5f) continue;

							float pos[3] = {};
							const UInt8* pPtr = locks[vl.pos.stream].base + v * locks[vl.pos.stream].stride + vl.pos.offset;
							if (!DecodeFloatN(pPtr, vl.pos.type, 3, pos)) { vertOk = false; break; }
							for (int k = 0; k < 3; k++) {
								bmin[k] = (std::min)(bmin[k], pos[k]);
								bmax[k] = (std::max)(bmax[k], pos[k]);
							}

							float uv[2] = { 0.0f, 0.0f };
							if (hasUv) {
								const UInt8* uPtr = locks[vl.uv.stream].base + v * locks[vl.uv.stream].stride + vl.uv.offset;
								if (!DecodeFloatN(uPtr, vl.uv.type, 2, uv)) { uv[0] = uv[1] = 0.0f; }
							}

							float nrm[3] = { 0.0f, 0.0f, 1.0f };
							if (hasNorm) {
								const UInt8* nPtr = locks[vl.norm.stream].base + v * locks[vl.norm.stream].stride + vl.norm.offset;
								if (!DecodeFloatN(nPtr, vl.norm.type, 3, nrm)) { nrm[0] = nrm[1] = 0.0f; nrm[2] = 1.0f; }
							}

							const UInt32 col = hasCol
								? DecodeColor32(locks[vl.col.stream].base + v * locks[vl.col.stream].stride + vl.col.offset, vl.col.type)
								: 0xFFFFFFFFu;

							oldToNew[v] = (SInt32)sTmpVerts.size();
							GpuWorldVertex dst = {};
							dst.px      = pos[0]; dst.py = pos[1]; dst.pz = pos[2];
							dst.u       = uv[0];  dst.v  = uv[1];
							dst.normOct = PackOctSnorm2x16(nrm[0], nrm[1], nrm[2]);
							dst.color   = col;
							sTmpVerts.push_back(dst);
						}

						const UInt32 vc = (UInt32)sTmpVerts.size();
						D3DINDEXBUFFER_DESC ibd = {};
						void* ibBits = nullptr;
						if (vertOk && vc > 0 && SUCCEEDED(data->IB->GetDesc(&ibd)) &&
							SUCCEEDED(data->IB->Lock(0, 0, &ibBits, D3DLOCK_READONLY)) && ibBits) {
							const bool is32 = (ibd.Format == D3DFMT_INDEX32);
							const UInt32 elemSize = is32 ? 4u : 2u;
							auto readIdx = [&](UInt32 idxPos) -> UInt32 {
								return is32 ? ((const UInt32*)ibBits)[idxPos] : (UInt32)((const UInt16*)ibBits)[idxPos];
							};

							sTmpIndices.clear();
							bool rangeBad = false;
							const UInt32 maxIbElems = ibd.Size / elemSize;
							auto emitTri = [&](UInt32 a, UInt32 b, UInt32 c) {
								if (a >= totalVc || b >= totalVc || c >= totalVc) { rangeBad = true; return; }
								if (a == b || b == c || a == c) return;
								const SInt32 na = oldToNew[a], nb = oldToNew[b], nc = oldToNew[c];
								if (na >= 0 && nb >= 0 && nc >= 0) {
									sTmpIndices.push_back((UInt32)na);
									sTmpIndices.push_back((UInt32)nb);
									sTmpIndices.push_back((UInt32)nc);
								}
							};

							if (data->PrimitiveType == D3DPT_TRIANGLELIST) {
								const UInt32 needed = data->TriCount * 3u;
								if (needed > maxIbElems) rangeBad = true;
								else {
									for (UInt32 i = 0; i < data->TriCount && !rangeBad; i++)
										emitTri(readIdx(i * 3u + 0u), readIdx(i * 3u + 1u), readIdx(i * 3u + 2u));
								}
							} else {
								UInt32 start = 0;
								const UInt32 numStrips = data->NumArrays ? data->NumArrays : 1u;
								for (UInt32 s = 0; s < numStrips && !rangeBad; s++) {
									const UInt32 len = data->ArrayLengths ? data->ArrayLengths[s] : (data->TriCount + 2u);
									if (start + len > maxIbElems) { rangeBad = true; break; }
									for (UInt32 j = 0; j + 2u < len && !rangeBad; j++) {
										UInt32 a = readIdx(start + j + 0u);
										UInt32 b = readIdx(start + j + 1u);
										UInt32 c = readIdx(start + j + 2u);
										if (j & 1u) std::swap(b, c);
										emitTri(a, b, c);
									}
									start += len;
								}
							}
							data->IB->Unlock();

							if (!rangeBad && !sTmpIndices.empty())
								return uploadAndCache(key, vc, bmin, bmax, hasCol);
						}
					}
				}
			}
		}

		// CPU-array fallback when D3D9 VBChip isn't packed yet
		if (!gd->m_pkVertex || gd->m_usVertices < 3u || !data->IndexArray || data->IndexCount < 3u)
			return nullptr;

		UInt64 cpuHash = 14695981039346656037ull;
		{
			auto mixBytes = [&](const void* ptr, size_t n) {
				const UInt8* p = (const UInt8*)ptr;
				for (size_t i = 0; i < n; i++) cpuHash = (cpuHash ^ p[i]) * 1099511628211ull;
			};
			const UInt32 vcCpu = gd->m_usVertices;
			mixBytes(&gd->m_pkVertex[0], sizeof(NiPoint3));
			mixBytes(&gd->m_pkVertex[vcCpu / 2u], sizeof(NiPoint3));
			mixBytes(&gd->m_pkVertex[vcCpu - 1u], sizeof(NiPoint3));
			mixBytes(&data->IndexCount, sizeof(data->IndexCount));
			mixBytes(&data->IndexArray[0], sizeof(UInt16));
			mixBytes(&data->IndexArray[data->IndexCount - 1u], sizeof(UInt16));
		}
		const MeshKey cpuKey = { data, nullptr, nullptr, gd->m_usVertices, 0u, 0u, 3u, cpuHash };
		auto cpuIt = sMeshCache.find(cpuKey);
		if (cpuIt != sMeshCache.end()) {
			cpuIt->second.lastUsedFrame = sInnerFrameSeq;
			cpuIt->second.lastMainFrame = sInnerFrameSeq;
			return &cpuIt->second;
		}

		const UInt32 total = gd->m_usVertices;
		const UInt32 uvSets = gd->m_usDataFlags & 0x3Fu;
		UInt32 vpm = 0u;
		if (gd->m_pkTexture && uvSets >= 2u) {
			const NiPoint2* uv1 = gd->m_pkTexture + total;
			while (vpm < total && uv1[vpm].x < 0.5f) vpm++;
		}
		if (vpm < 3u || vpm >= total) {
			vpm = 0u;
			const UInt32 maxN = (std::min<UInt32>)(228u, total / 3u);
			for (UInt32 N = maxN; N >= 2u; N--) {
				if (total % N != 0u) continue;
				const UInt32 k = total / N;
				if (memcmp(gd->m_pkVertex, gd->m_pkVertex + k, k * sizeof(NiPoint3)) == 0 &&
					memcmp(gd->m_pkVertex, gd->m_pkVertex + (N - 1u) * k, k * sizeof(NiPoint3)) == 0) {
					vpm = k;
					break;
				}
			}
			if (vpm == 0u) vpm = total;
		}
		if (vpm < 3u || vpm > total) return nullptr;

		sTmpVerts.clear();
		sTmpVerts.reserve(vpm);
		float bmin[3] = { FLT_MAX, FLT_MAX, FLT_MAX };
		float bmax[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
		const bool hasNorm = gd->m_pkNormal != nullptr;
		const bool hasUv   = gd->m_pkTexture != nullptr && uvSets >= 1u;
		const bool hasCol  = gd->m_pkColor != nullptr;
		auto to8 = [](float v) -> UInt32 {
			if (v <= 0.0f) return 0u;
			if (v >= 1.0f) return 255u;
			return (UInt32)(v * 255.0f + 0.5f);
		};

		for (UInt32 v = 0; v < vpm; v++) {
			const NiPoint3& p = gd->m_pkVertex[v];
			bmin[0] = (std::min)(bmin[0], p.x); bmin[1] = (std::min)(bmin[1], p.y); bmin[2] = (std::min)(bmin[2], p.z);
			bmax[0] = (std::max)(bmax[0], p.x); bmax[1] = (std::max)(bmax[1], p.y); bmax[2] = (std::max)(bmax[2], p.z);

			const NiPoint3 n = hasNorm ? gd->m_pkNormal[v] : NiPoint3(0.0f, 0.0f, 1.0f);
			const float u0 = hasUv ? gd->m_pkTexture[v].x : 0.0f;
			const float v0 = hasUv ? gd->m_pkTexture[v].y : 0.0f;
			UInt32 col = 0xFFFFFFFFu;
			if (hasCol) {
				const NiColorAlpha& c = gd->m_pkColor[v];
				col = (to8(c.a) << 24u) | (to8(c.r) << 16u) | (to8(c.g) << 8u) | to8(c.b);
			}

			GpuWorldVertex dst = {};
			dst.px      = p.x; dst.py = p.y; dst.pz = p.z;
			dst.u       = u0;  dst.v  = v0;
			dst.normOct = PackOctSnorm2x16(n.x, n.y, n.z);
			dst.color   = col;
			sTmpVerts.push_back(dst);
		}

		sTmpIndices.clear();
		const UInt16* ia = data->IndexArray;
		const UInt32 icTotal = data->IndexCount;
		auto emitCpuTri = [&](UInt32 a, UInt32 b, UInt32 c) {
			if (a < vpm && b < vpm && c < vpm && a != b && b != c && a != c) {
				sTmpIndices.push_back(a);
				sTmpIndices.push_back(b);
				sTmpIndices.push_back(c);
			}
		};

		if (data->PrimitiveType == D3DPT_TRIANGLELIST) {
			const UInt32 tris = (std::min)(data->TriCount, icTotal / 3u);
			for (UInt32 i = 0; i < tris; i++)
				emitCpuTri(ia[i * 3u + 0u], ia[i * 3u + 1u], ia[i * 3u + 2u]);
		} else {
			UInt32 start = 0;
			const UInt32 numStrips = data->NumArrays ? data->NumArrays : 1u;
			for (UInt32 s = 0; s < numStrips && start < icTotal; s++) {
				const UInt32 len = data->ArrayLengths ? (UInt32)data->ArrayLengths[s] : (data->TriCount + 2u);
				if (start + len > icTotal) break;
				for (UInt32 j = 0; j + 2u < len; j++) {
					UInt32 a = ia[start + j + 0u];
					UInt32 b = ia[start + j + 1u];
					UInt32 c = ia[start + j + 2u];
					if (j & 1u) std::swap(b, c);
					emitCpuTri(a, b, c);
				}
				start += len;
			}
		}

		if (sTmpIndices.empty()) return nullptr;
		return uploadAndCache(cpuKey, vpm, bmin, bmax, hasCol);
	}

	inline void RecordSkipFlagBits(UInt32 mask, UInt32 bits[32]) {
		while (mask) {
			unsigned long idx = 0;
			_BitScanForward(&idx, mask);
			bits[idx]++;
			mask &= mask - 1u;
		}
	}

	struct SkinnedPrep {
		const NiSkinPartition::Partition* parts[16] = {};
		const CachedMesh* meshes[16] = {};
		float bmin[16][3] = {};
		float bmax[16][3] = {};
		UInt32 partCount = 0u;
		UInt32 totalBones = 0u;
		bool unrenderable = false;
	};

	// Phase 4: single-SEH bone builder (1 __try per mesh instead of 1 per bone) + fast IEEE-754 finite checks.
	template<bool ComputeBounds>
	__declspec(noinline) bool PrepareSkinnedBonesLoopT(
		const NiSkinInstance* skin,
		const NiSkinData* sd,
		const NiSkinPartition::Partition* const* parts,
		UInt32 partCount,
		const double camOrigin[3],
		float* outBones,
		UInt8* boneBuilt,
		float outBmin[][3],
		float outBmax[][3]) {
		__try {
			const UInt32 totalSkinBones = skin->Bones;
			NiAVObject* const* boneObjs = skin->BoneObjects;
			const auto* boneData = sd->BoneData;
			for (UInt32 i = 0; i < partCount; i++) {
				const NiSkinPartition::Partition* part = parts[i];
				const UInt32 pBonesCount = part->Bones;
				const UInt16* pBones = part->pBones;
				float bmin0 = FLT_MAX, bmin1 = FLT_MAX, bmin2 = FLT_MAX;
				float bmax0 = -FLT_MAX, bmax1 = -FLT_MAX, bmax2 = -FLT_MAX;
				for (UInt32 b = 0; b < pBonesCount; b++) {
					if (b + 2u < pBonesCount) {
						const UInt16 nb = pBones[b + 2u];
						if (nb < totalSkinBones) {
							const NiAVObject* nbone = boneObjs[nb];
							if ((uintptr_t)nbone >= 0x10000u) {
								_mm_prefetch((const char*)nbone, _MM_HINT_T0);
								_mm_prefetch((const char*)nbone + 64, _MM_HINT_T0);
								_mm_prefetch((const char*)nbone + 128, _MM_HINT_T0);
							}
						}
					}
					const UInt16 gb = pBones[b];
					if (gb >= totalSkinBones) return false;
					if (boneBuilt[gb]) {
						if constexpr (!ComputeBounds) continue;
						const NiTransform& a = boneObjs[gb]->m_worldTransform;
						const NiBound& bnd = boneData[gb].Bound;
						const float cx = (float)((double)a.pos.x + (double)a.scale * (a.rot.data[0][0] * bnd.Center.x + a.rot.data[0][1] * bnd.Center.y + a.rot.data[0][2] * bnd.Center.z) - camOrigin[0]);
						const float cy = (float)((double)a.pos.y + (double)a.scale * (a.rot.data[1][0] * bnd.Center.x + a.rot.data[1][1] * bnd.Center.y + a.rot.data[1][2] * bnd.Center.z) - camOrigin[1]);
						const float cz = (float)((double)a.pos.z + (double)a.scale * (a.rot.data[2][0] * bnd.Center.x + a.rot.data[2][1] * bnd.Center.y + a.rot.data[2][2] * bnd.Center.z) - camOrigin[2]);
						const float rad = fabsf(a.scale) * (bnd.Radius > 0.0f ? bnd.Radius : 8.0f) + 2.0f;
						if (cx - rad < bmin0) bmin0 = cx - rad; if (cx + rad > bmax0) bmax0 = cx + rad;
						if (cy - rad < bmin1) bmin1 = cy - rad; if (cy + rad > bmax1) bmax1 = cy + rad;
						if (cz - rad < bmin2) bmin2 = cz - rad; if (cz + rad > bmax2) bmax2 = cz + rad;
						continue;
					}
					const NiAVObject* bone = boneObjs[gb];
					if ((uintptr_t)bone < 0x10000u) return false;
					const uintptr_t vt = *reinterpret_cast<const uintptr_t*>(bone);
					if (vt < 0x00FDF000u || vt >= 0x01183000u) return false;

					const NiTransform& a = bone->m_worldTransform;
					if (!IsFiniteFast(a.pos.x) || !IsFiniteFast(a.pos.y) || !IsFiniteFast(a.pos.z) || !IsFiniteFast(a.scale))
						return false;

					boneBuilt[gb] = 1u;
					const NiTransform& sb = boneData[gb].SkinToBone;
					const float scB = a.scale * sb.scale;
					float* m = outBones + (size_t)gb * 12u;
					for (int r = 0; r < 3; r++) {
						const float ar0 = a.rot.data[r][0], ar1 = a.rot.data[r][1], ar2 = a.rot.data[r][2];
						m[r * 4 + 0] = scB * (ar0 * sb.rot.data[0][0] + ar1 * sb.rot.data[1][0] + ar2 * sb.rot.data[2][0]);
						m[r * 4 + 1] = scB * (ar0 * sb.rot.data[0][1] + ar1 * sb.rot.data[1][1] + ar2 * sb.rot.data[2][1]);
						m[r * 4 + 2] = scB * (ar0 * sb.rot.data[0][2] + ar1 * sb.rot.data[1][2] + ar2 * sb.rot.data[2][2]);
						const double ap = r == 0 ? a.pos.x : (r == 1 ? a.pos.y : a.pos.z);
						const double off = ar0 * sb.pos.x + ar1 * sb.pos.y + ar2 * sb.pos.z;
						m[r * 4 + 3] = (float)(ap + (double)a.scale * off - camOrigin[r]);
					}
					UInt32 bits[12];
					std::memcpy(bits, m, sizeof(bits));
					UInt32 bad = 0u;
					for (int k = 0; k < 12; k++) bad |= ((bits[k] & 0x7F800000u) == 0x7F800000u);
					if (bad) return false;

					if constexpr (ComputeBounds) {
						const NiBound& bnd = boneData[gb].Bound;
						const float cx = (float)((double)a.pos.x + (double)a.scale * (a.rot.data[0][0] * bnd.Center.x + a.rot.data[0][1] * bnd.Center.y + a.rot.data[0][2] * bnd.Center.z) - camOrigin[0]);
						const float cy = (float)((double)a.pos.y + (double)a.scale * (a.rot.data[1][0] * bnd.Center.x + a.rot.data[1][1] * bnd.Center.y + a.rot.data[1][2] * bnd.Center.z) - camOrigin[1]);
						const float cz = (float)((double)a.pos.z + (double)a.scale * (a.rot.data[2][0] * bnd.Center.x + a.rot.data[2][1] * bnd.Center.y + a.rot.data[2][2] * bnd.Center.z) - camOrigin[2]);
						const float rad = fabsf(a.scale) * (bnd.Radius > 0.0f ? bnd.Radius : 8.0f) + 2.0f;
						if (cx - rad < bmin0) bmin0 = cx - rad; if (cx + rad > bmax0) bmax0 = cx + rad;
						if (cy - rad < bmin1) bmin1 = cy - rad; if (cy + rad > bmax1) bmax1 = cy + rad;
						if (cz - rad < bmin2) bmin2 = cz - rad; if (cz + rad > bmax2) bmax2 = cz + rad;
					}
				}
				if constexpr (ComputeBounds) {
					if (!IsFiniteFast(bmin0) || !IsFiniteFast(bmin1) || !IsFiniteFast(bmin2) ||
						!IsFiniteFast(bmax0) || !IsFiniteFast(bmax1) || !IsFiniteFast(bmax2) ||
						!(bmin0 < bmax0 && bmin1 < bmax1 && bmin2 < bmax2)) return false;
					outBmin[i][0] = bmin0; outBmin[i][1] = bmin1; outBmin[i][2] = bmin2;
					outBmax[i][0] = bmax0; outBmax[i][1] = bmax1; outBmax[i][2] = bmax2;
				}
			}
			return true;
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			return false;
		}
	}

	inline bool PrepareSkinnedBonesLoop(
		const NiSkinInstance* skin,
		const NiSkinData* sd,
		const NiSkinPartition::Partition* const* parts,
		UInt32 partCount,
		const double camOrigin[3],
		bool computeBounds,
		float* outBones,
		UInt8* boneBuilt,
		float outBmin[][3],
		float outBmax[][3]) {
		return computeBounds
			? PrepareSkinnedBonesLoopT<true>(skin, sd, parts, partCount, camOrigin, outBones, boneBuilt, outBmin, outBmax)
			: PrepareSkinnedBonesLoopT<false>(skin, sd, parts, partCount, camOrigin, outBones, boneBuilt, outBmin, outBmax);
	}

	__declspec(noinline) bool ComputeSkinnedBoundsLoop(
		const NiSkinInstance* skin,
		const NiSkinData* sd,
		const NiSkinPartition::Partition* const* parts,
		UInt32 partCount,
		const double camOrigin[3],
		float outBmin[][3],
		float outBmax[][3]) {
		__try {
			const UInt32 totalSkinBones = skin->Bones;
			NiAVObject* const* boneObjs = skin->BoneObjects;
			const auto* boneData = sd->BoneData;
			for (UInt32 i = 0; i < partCount; i++) {
				const NiSkinPartition::Partition* part = parts[i];
				const UInt32 pBonesCount = part->Bones;
				const UInt16* pBones = part->pBones;
				float bmin0 = FLT_MAX, bmin1 = FLT_MAX, bmin2 = FLT_MAX;
				float bmax0 = -FLT_MAX, bmax1 = -FLT_MAX, bmax2 = -FLT_MAX;
				for (UInt32 b = 0; b < pBonesCount; b++) {
					const UInt16 gb = pBones[b];
					if (gb >= totalSkinBones) return false;
					const NiAVObject* bone = boneObjs[gb];
					if ((uintptr_t)bone < 0x10000u) return false;
					const NiTransform& a = bone->m_worldTransform;
					const NiBound& bnd = boneData[gb].Bound;
					const float cx = (float)((double)a.pos.x + (double)a.scale * (a.rot.data[0][0] * bnd.Center.x + a.rot.data[0][1] * bnd.Center.y + a.rot.data[0][2] * bnd.Center.z) - camOrigin[0]);
					const float cy = (float)((double)a.pos.y + (double)a.scale * (a.rot.data[1][0] * bnd.Center.x + a.rot.data[1][1] * bnd.Center.y + a.rot.data[1][2] * bnd.Center.z) - camOrigin[1]);
					const float cz = (float)((double)a.pos.z + (double)a.scale * (a.rot.data[2][0] * bnd.Center.x + a.rot.data[2][1] * bnd.Center.y + a.rot.data[2][2] * bnd.Center.z) - camOrigin[2]);
					const float rad = fabsf(a.scale) * (bnd.Radius > 0.0f ? bnd.Radius : 8.0f) + 2.0f;
					if (cx - rad < bmin0) bmin0 = cx - rad; if (cx + rad > bmax0) bmax0 = cx + rad;
					if (cy - rad < bmin1) bmin1 = cy - rad; if (cy + rad > bmax1) bmax1 = cy + rad;
					if (cz - rad < bmin2) bmin2 = cz - rad; if (cz + rad > bmax2) bmax2 = cz + rad;
				}
				if (!IsFiniteFast(bmin0) || !IsFiniteFast(bmin1) || !IsFiniteFast(bmin2) ||
					!IsFiniteFast(bmax0) || !IsFiniteFast(bmax1) || !IsFiniteFast(bmax2) ||
					!(bmin0 < bmax0 && bmin1 < bmax1 && bmin2 < bmax2)) return false;
				outBmin[i][0] = bmin0; outBmin[i][1] = bmin1; outBmin[i][2] = bmin2;
				outBmax[i][0] = bmax0; outBmax[i][1] = bmax1; outBmax[i][2] = bmax2;
			}
			return true;
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			return false;
		}
	}

	bool PrepareSkinnedPartitions(const NiSkinInstance* skin, const double camOrigin[3], bool computeBounds, SkinnedPrep& out) {
		out = {};
		const NiSkinData* sd = skin->SkinData;
		const NiSkinPartition* parts = skin->SkinPartition;
		if (!sd || !sd->BoneData || !skin->BoneObjects || !skin->Bones || skin->Bones > 512u || skin->Bones > sd->Bones ||
			!parts || !parts->Partitions || !parts->PartitionsCount || parts->PartitionsCount > 16u) {
			return false;
		}
		const UInt32 fn = TheFrameRateManager ? TheFrameRateManager->FrameNumber : 0u;
		if (fn != sFrameBuiltSkinFrame) {
			sFrameBuiltSkinFrame = fn;
			sFrameBuiltSkinCache.Clear();
			sFrameBuiltSkinBones.clear();
		}
		if (const CachedBuiltSkin* cbs = sFrameBuiltSkinCache.Find(skin)) {
			if (cbs->bones == skin->Bones &&
				cbs->cam[0] == camOrigin[0] && cbs->cam[1] == camOrigin[1] && cbs->cam[2] == camOrigin[2] &&
				(size_t)cbs->boneOffset + (size_t)cbs->bones * 12u <= sFrameBuiltSkinBones.size()) {
				out.partCount  = cbs->partCount;
				out.totalBones = cbs->totalBones;
				for (UInt32 i = 0; i < cbs->partCount; i++) out.parts[i] = cbs->parts[i];
				if (computeBounds) {
					if (cbs->hasBounds) {
						std::memcpy(out.bmin, cbs->bmin, sizeof(out.bmin));
						std::memcpy(out.bmax, cbs->bmax, sizeof(out.bmax));
					} else {
						if (!ComputeSkinnedBoundsLoop(skin, sd, out.parts, out.partCount, camOrigin, out.bmin, out.bmax))
							return false;
						CachedBuiltSkin* mut = const_cast<CachedBuiltSkin*>(cbs);
						std::memcpy(mut->bmin, out.bmin, sizeof(mut->bmin));
						std::memcpy(mut->bmax, out.bmax, sizeof(mut->bmax));
						mut->hasBounds = true;
					}
				}
				const size_t nFloats = (size_t)cbs->bones * 12u;
				sTmpSkinBones.resize(nFloats);
				std::memcpy(sTmpSkinBones.data(), &sFrameBuiltSkinBones[cbs->boneOffset], nFloats * sizeof(float));
				return true;
			}
		}

		const BSDismemberSkinInstance* dism = skin->IsKindOf<BSDismemberSkinInstance>() ? (const BSDismemberSkinInstance*)skin : nullptr;
		if (dism && !dism->IsRenderable) {
			out.unrenderable = true;
			return false;
		}

		for (UInt32 p = 0; p < parts->PartitionsCount; p++) {
			if (dism && dism->partitions && p < dism->partitionNumber && !dism->partitions[p].Enabled) continue;
			const NiSkinPartition::Partition* part = &parts->Partitions[p];
			if (!part->BuffData || !part->pBones || !part->Bones || part->Bones > 256u || part->BonesPerVertex > 4u)
				return false;
			out.parts[out.partCount++] = part;
			out.totalBones += part->Bones;
		}
		if (out.partCount == 0u) return false;

		const size_t nFloats = (size_t)skin->Bones * 12u;
		sTmpSkinBones.assign(nFloats, 0.0f);
		UInt8 boneBuilt[512] = {};
		if (!PrepareSkinnedBonesLoop(skin, sd, out.parts, out.partCount, camOrigin, computeBounds, sTmpSkinBones.data(), boneBuilt, out.bmin, out.bmax))
			return false;

		if (sFrameBuiltSkinBones.size() + nFloats <= 65536u * 12u) {
			CachedBuiltSkin cbs = {};
			cbs.cam[0]     = camOrigin[0];
			cbs.cam[1]     = camOrigin[1];
			cbs.cam[2]     = camOrigin[2];
			cbs.boneOffset = (UInt32)sFrameBuiltSkinBones.size();
			cbs.bones      = skin->Bones;
			cbs.partCount  = out.partCount;
			cbs.totalBones = out.totalBones;
			for (UInt32 i = 0; i < out.partCount; i++) cbs.parts[i] = out.parts[i];
			if (computeBounds) {
				std::memcpy(cbs.bmin, out.bmin, sizeof(cbs.bmin));
				std::memcpy(cbs.bmax, out.bmax, sizeof(cbs.bmax));
				cbs.hasBounds = true;
			}
			sFrameBuiltSkinBones.insert(sFrameBuiltSkinBones.end(), sTmpSkinBones.begin(), sTmpSkinBones.end());
			sFrameBuiltSkinCache.InsertOrAssign(skin, cbs);
		}
		return true;
	}

	UInt32 SafeResolveGeometryRefFid(const NiGeometry* g) {
		__try {
			const NiAVObject* cur = (const NiAVObject*)g;
			for (int depth = 0; cur && depth < 16; depth++) {
				if (depth > 0 && (uintptr_t)cur > 0x10000u && const_cast<NiAVObject*>(cur)->IsFadeNode()) {
					const TESObjectREFR* r = *(const TESObjectREFR* const*)((const UInt8*)cur + 0xCC);
					if (r && (uintptr_t)r > 0x10000u && r->refID != 0u) return r->refID;
				}
				cur = (const NiAVObject*)cur->m_parent;
			}
		} __except (EXCEPTION_EXECUTE_HANDLER) {}
		return 0u;
	}

	// Optional zero-dependency bridge to NVActorPerf.dll (Phase 4 distant FaceGen freeze).
	using FnActorPerfIsFaceGenFrozen = bool(__cdecl*)(const void*);
	static FnActorPerfIsFaceGenFrozen sActorPerfIsFaceGenFrozen = nullptr;
	static bool sActorPerfBridgeChecked = false;
	static void RefreshActorPerfBridge() {
		if (sActorPerfBridgeChecked) return;
		sActorPerfBridgeChecked = true;
		if (HMODULE h = GetModuleHandleA("NVActorPerf.dll")) {
			sActorPerfIsFaceGenFrozen = reinterpret_cast<FnActorPerfIsFaceGenFrozen>(
				GetProcAddress(h, "NVActorPerf_IsFaceGenFrozen"));
			if (sActorPerfIsFaceGenFrozen)
				Logger::Log("GPU DRIVEN WORLD: NVActorPerf.dll Phase 4 FaceGen-freeze bridge active");
		}
	}

	// Phase 6 + NVActorPerf Phase 4: locate BSFaceGenNiNode ancestor (if any) so live-morphed heads
	// stay on D3D9 while static SkinShader body/arm/hand meshes and NVActorPerf-frozen distant heads can claim into GDW.
	const NiNode* FindFaceGenNodeAncestor(const NiGeometry* g) {
		if (!g) return nullptr;
		static const NiRTTI* sFaceGenNodeRtti = nullptr;
		const NiNode* cur = g->m_parent;
		for (int depth = 0; cur && (uintptr_t)cur >= 0x10000u && depth < 6; depth++, cur = cur->m_parent) {
			const NiRTTI* r = cur->GetRTTI();
			if (sFaceGenNodeRtti) {
				for (; r; r = r->parent) if (r == sFaceGenNodeRtti) return cur;
			} else {
				for (; r; r = r->parent) {
					if (r->name && std::strcmp(r->name, "BSFaceGenNiNode") == 0) {
						sFaceGenNodeRtti = r;
						return cur;
					}
				}
			}
		}
		return nullptr;
	}

	void ClaimCompanionPasses(NiGeometry* g, const BSShaderProperty* prop, bool skipEnvPass, bool isSkinShader = false, bool skipSkinSpec = false, bool isParallaxShader = false) {
		if (!g || !prop) return;
		const FoldFog::PassArrayView* pa = (const FoldFog::PassArrayView*)prop->pRenderPassArray;
		if (!pa || !pa->base || pa->count == 0u || pa->count > 32u) return;
		for (UInt32 i = 0u; i < pa->count; i++) {
			const PointShadowForward::RenderPassView* cp = pa->base[i];
			if (!cp || cp->geometry != g) continue;
			if (isSkinShader && GpuWorldEligibility::IsSkinCompanionPass(cp->passEnum, skipSkinSpec)) {
				sClaimedPasses.Insert(cp);
				continue;
			}
			if (isParallaxShader && DeferredRenderer::Live && GpuWorldEligibility::IsParallaxCompanionPass(cp->passEnum)) {
				sClaimedPasses.Insert(cp);
				continue;
			}
			if (FoldFog::On && GpuWorldEligibility::IsCompanionFogPass(cp->passEnum)) {
				FoldFog::Find(g, true);
				sClaimedPasses.Insert(cp);
				sCompanionFogClaimed++;
			} else if (skipEnvPass && GpuWorldEligibility::IsCompanionEnvPass(cp->passEnum)) {
				const UInt32 flags = prop->ulFlags[0];
				if ((flags & ((1u << BSSP_EYE_ENVIRONMENT_MAPPING) | (1u << BSSP_WINDOW_ENVIRONMENT_MAPPING))) == 0u &&
					!EyeMesh::Is(prop)) {
					sClaimedPasses.Insert(cp);
					sCompanionEnvClaimed++;
				}
			}
		}
	}

	bool TryClaimNoLightPass(const UInt8* pass, UInt16 passId, UInt32& budgetMeshes, UInt32& budgetBytes, const bool isExterior) {
		if (!pass || !pass[7]) return false;
		const UInt8* geometryPtr = *(const UInt8* const*)pass;
		if (!geometryPtr) return false;
		const UInt32 vt = *(const UInt32*)geometryPtr;
		if (vt != kVtblTriShape && vt != kVtblTriStrips) return false;

		NiGeometry* g = (NiGeometry*)geometryPtr;
		if (g->skinInstance) return false;
		const NiGeometryData* gd = g->geomData;
		const UInt32 dvt = gd ? *(const UInt32*)gd : 0u;
		if (dvt != kVtblTriShapeData && dvt != kVtblTriStripsData) return false;

		const UInt8* prop = (const UInt8*)g->propertyState.m_spShadeProperty;
		const UInt32 propVt = prop ? *(const UInt32*)prop : 0u;
		const UInt32 shaderVt = g->shader ? *(const UInt32*)g->shader : 0u;
		if (!GpuWorldEligibility::IsClaimableNoLightShader(propVt, shaderVt, false)) return false;

		const BSShaderProperty* pp = (const BSShaderProperty*)prop;
		if (pp->fAlpha < 0.999f || pp->fFadeAlpha < 0.999f || pp->fDepthBias != 0.0f) return false;
		const NiAlphaProperty* alpha = g->propertyState.m_spAlphaProperty;
		if (alpha && (alpha->flags & NiAlphaProperty::ALPHA_BLEND_MASK)) return false;
		UInt16 alphaTestFunc = 0u;
		const bool alphaTest = alpha && (alpha->flags & NiAlphaProperty::TEST_ENABLE_MASK) != 0u;
		if (alphaTest) {
			alphaTestFunc = (UInt16)((alpha->flags >> 10) & 7u);
			if (alphaTestFunc != 4u && alphaTestFunc != 6u) return false;
		}
		const UInt32 fl0 = pp->ulFlags[0];
		const UInt32 fl1 = pp->ulFlags[1];
		if ((fl0 & 0x80000000u) == 0u || (fl1 & 0x00000001u) == 0u) return false;
		constexpr UInt32 kSkipNoLight0 =
			(1u << BSSP_DECAL) | (1u << BSSP_DYNAMIC_DECAL) | (1u << BSSP_REFRACTION) | (1u << BSSP_FIRE_REFRACTION) |
			0x00000002u | 0x00000008u;
		if ((fl0 & kSkipNoLight0) != 0u || (fl1 & 0x00010000u) != 0u) return false;

		// GDW-13: Accept null baseTex on opaque (!alphaTest) NoLight meshes (GpuWorld.frag:324 defaults diffSample=vec4(1));
		// dynamic NiRenderedTexture stays on D3D9, and alphaTest still requires a real NiSourceTexture.
		NiTexture* baseTex = *(NiTexture* const*)(prop + 0x60u);
		if (baseTex && *(const UInt32*)baseTex != Ring0Classifier::kVtblNiSourceTexture) return false;
		if (!baseTex && alphaTest) return false;
		NiSourceTexture* diffTex = (NiSourceTexture*)baseTex;

		if (sInstances.size() >= kMaxInstances) return false;
		UINT diffSlot = 0u;
		if (diffTex && !RegisterSourceTexture(diffTex, diffSlot)) return false;
		const CachedMesh* mesh = GetOrUploadMesh(gd->m_pkBuffData, false, 0u, 0u, budgetMeshes, budgetBytes, true);
		if (!mesh) return false;

		if (!DeferredRenderer::Marked(g, true)) return false;
		MaterialResolver::GpuMaterialDesc md = {};
		md.flags = MaterialResolver::kMatFlagUnlit;
		md.roughMin = -1.0f;
		md.reflMult = 1.0f;
		const UInt32 matIdx = AllocInnerMaterial(md);

		const NiTransform& xf = g->m_worldTransform;
		const float sc = xf.scale;
		const auto& r = xf.rot.data;
		const float det =
			r[0][0] * (r[1][1] * r[2][2] - r[1][2] * r[2][1]) -
			r[0][1] * (r[1][0] * r[2][2] - r[1][2] * r[2][0]) +
			r[0][2] * (r[1][0] * r[2][1] - r[1][1] * r[2][0]);
		const NiStencilProperty* stencil = (const NiStencilProperty*)g->propertyState.m_spStencilProperty;
		const bool drawCw = stencil && stencil->GetDrawMode() == NiStencilProperty::DRAW_CW;
		const bool twoSided = (stencil && stencil->GetDrawMode() == NiStencilProperty::DRAW_BOTH) || (((det * sc) < 0.0f) != drawCw);

		const UInt32 clampMode = *(const UInt32*)(prop + 0x6Cu);
		const bool clampU = (clampMode == 0u || clampMode == 1u);
		const bool clampV = (clampMode == 0u || clampMode == 2u);
		const bool hasVColor = (passId == 0x43u || passId == 0x45u);
		const float alphaRef = alphaTest
			? ((alphaTestFunc == 4u)
				? ((alpha->alphaTestRef >= 255u) ? 1.01f : ((float)alpha->alphaTestRef + 0.5f) / 255.0f)
				: ((float)alpha->alphaTestRef / 255.0f))
			: 0.0f;

		UInt32 flags = (1u << 8u); // matClass = 1
		if (twoSided)  flags |= kFlagTwoSided;
		if (alphaTest) flags |= kFlagAlphaTest;
		if (clampU)    flags |= kFlagClampU;
		if (clampV)    flags |= kFlagClampV;
		if (hasVColor) flags |= kFlagHasVColor;
		if (isExterior) flags |= kFlagIsExterior;
		if (mesh->hasTangent) flags |= kFlagHasTangent;

		GpuWorldInstance inst = {};
		inst.row0[0] = r[0][0] * sc; inst.row0[1] = r[0][1] * sc; inst.row0[2] = r[0][2] * sc;
		inst.row0[3] = (float)((double)xf.pos.x - sCamOrigin[0]);
		inst.row1[0] = r[1][0] * sc; inst.row1[1] = r[1][1] * sc; inst.row1[2] = r[1][2] * sc;
		inst.row1[3] = (float)((double)xf.pos.y - sCamOrigin[1]);
		inst.row2[0] = r[2][0] * sc; inst.row2[1] = r[2][1] * sc; inst.row2[2] = r[2][2] * sc;
		inst.row2[3] = (float)((double)xf.pos.z - sCamOrigin[2]);
		inst.bmin[0] = mesh->bmin[0]; inst.bmin[1] = mesh->bmin[1]; inst.bmin[2] = mesh->bmin[2]; inst.bmin[3] = alphaRef;
		inst.bmax[0] = mesh->bmax[0]; inst.bmax[1] = mesh->bmax[1]; inst.bmax[2] = mesh->bmax[2]; inst.bmax[3] = 1.0f;
		inst.geom[0] = mesh->firstIndex;
		inst.geom[1] = mesh->indexCount;
		inst.geom[2] = mesh->vertexOffset;
		inst.geom[3] = flags;
		inst.tex[0]  = diffSlot;
		const NiMaterialProperty* mat = (const NiMaterialProperty*)g->propertyState.m_spMaterialProperty;
		if (mat && (passId == 0x44u || passId == 0x45u)) {
			const NiColor* extEmit = mat->pExternalEmittance;
			const NiColor baseEmit = (extEmit && (uintptr_t)extEmit > 0x10000u) ? *extEmit : mat->emit;
			const float emitScale = sUseHdr ? (sHdrEmitScale * mat->fEmitMult) : (std::min)(mat->fEmitMult, 1.0f);
			inst.matParams[2]  = baseEmit.r * emitScale;
			inst.matParams[3]  = baseEmit.g * emitScale;
			inst.matParams2[0] = baseEmit.b * emitScale;
		}
		inst.matParams[0]  = -1.0f;
		inst.matParams2[1] = (float)matIdx;
		sInstances.push_back(inst);
		if (DeferredRenderer::PlainOf) *DeferredRenderer::PlainOf = true;
		sClaimedPasses.Insert(pass);
		sNoLightClaimed++;
		sClaimedCount++;
		return true;
	}

	void RefreshHdrEmitScale() {
		sUseHdr = (*(const UInt8*)0x011F941E) != 0;
		sHdrEmitScale = 1.0f;
		if (sUseHdr) {
			// ShadowLightShader::SetEmitConstant (0x00C03180): ImageSpaceManager (0x011F91AC) -> +0x08 -> +0x04 -> +0x6C -> +0x0C (fEmissiveMult)
			const UInt8* ism = *(const UInt8* const*)0x011F91AC;
			const UInt8* grp = ism ? *(const UInt8* const*)(ism + 0x08) : nullptr;
			const UInt8* m0  = grp ? *(const UInt8* const*)(grp + 0x04) : nullptr;
			const UInt8* cfg = m0  ? *(const UInt8* const*)(m0  + 0x6C) : nullptr;
			if (cfg) {
				const float s = *(const float*)(cfg + 0x0C);
				if (std::isfinite(s) && s >= 0.0f && s <= 100.0f) sHdrEmitScale = s;
			}
		}
	}

	bool BuildRing0Geom(NiGeometry* g, const double anchor[3], Ring0World::RawInstance& outRaw, uint32_t& outIdxCount, bool& outSpec, bool& outHasRmaos, bool& outCastsShadow, bool& outNeedsLegacyEnvPass, uint32_t outTexSlots[6]) {
		outIdxCount = 0u; outSpec = false; outHasRmaos = false; outCastsShadow = false; outNeedsLegacyEnvPass = false;
		if (outTexSlots) std::memset(outTexSlots, 0, sizeof(uint32_t) * 6u);
		if (!g || g->skinInstance) return false;
		const UInt32 vt = *(const UInt32*)g;
		if (vt != kVtblTriShape && vt != kVtblTriStrips) return false;
		const NiGeometryData* gd = g->geomData;
		const UInt32 dvt = gd ? *(const UInt32*)gd : 0u;
		if (dvt != kVtblTriShapeData && dvt != kVtblTriStripsData) return false;

		const UInt8* prop = (const UInt8*)g->propertyState.m_spShadeProperty;
		const UInt32 propVt = prop ? *(const UInt32*)prop : 0u;
		const UInt32 shaderVt = g->shader ? *(const UInt32*)g->shader : 0u;
		if (!GpuWorldEligibility::IsClaimableWorldShader(propVt, shaderVt, sObjDisplaceLive, false)) return false;

		const BSShaderPPLightingProperty* pp = (const BSShaderPPLightingProperty*)prop;
		if (pp->fAlpha < 0.999f || pp->fFadeAlpha < 0.999f || pp->fDepthBias != 0.0f) return false;
		const NiAlphaProperty* alpha = g->propertyState.m_spAlphaProperty;
		if (alpha && (alpha->flags & NiAlphaProperty::ALPHA_BLEND_MASK)) return false;
		UInt16 alphaTestFunc = 0u;
		const bool alphaTest = alpha && (alpha->flags & NiAlphaProperty::TEST_ENABLE_MASK) != 0u;
		if (alphaTest) {
			alphaTestFunc = (UInt16)((alpha->flags >> 10) & 7u);
			if (alphaTestFunc != 4u && alphaTestFunc != 6u) return false;
		}
		const UInt32 fl0 = pp->ulFlags[0];
		const UInt32 fl1 = pp->ulFlags[1];
		if (GpuWorldEligibility::RequiresNifZStateFlags(propVt) &&
			((fl0 & 0x80000000u) == 0u || (fl1 & 0x00000001u) == 0u)) return false;

		constexpr UInt32 kSpecialEnv = (1u << BSSP_EYE_ENVIRONMENT_MAPPING) | (1u << BSSP_WINDOW_ENVIRONMENT_MAPPING);
		constexpr UInt32 kParallax = BSShaderProperty::Parallax_Shader | BSShaderProperty::Parallax_Occlusion;
		constexpr UInt32 kOtherSkip0 =
			BSShaderProperty::Model_Space_Normals | BSShaderProperty::FaceGen | BSShaderProperty::Hair |
			BSShaderProperty::Landscape | BSShaderProperty::Tree_Billboard |
			0x00000002u | 0x00000008u | 0x00080000u |
			(1u << BSSP_REFRACTION) | (1u << BSSP_FIRE_REFRACTION) | (1u << BSSP_DYNAMIC_DECAL);
		constexpr UInt32 kSkip1 =
			0x00000002u | 0x00000004u | 0x00002000u | 0x00010000u | 0x00020000u | 0x00080000u | 0x00200000u;
		UInt32 r0Skip0 = kOtherSkip0 & ~BSShaderProperty::Model_Space_Normals;
		if (shaderVt == kVtblShadowLight || shaderVt == kVtblParallaxShader) r0Skip0 &= ~0x00000008u; // opaque Vertex_Alpha
		if ((fl0 & kSpecialEnv) != 0u || (fl0 & r0Skip0) != 0u || (fl1 & kSkip1) != 0u)
			return false;

		const bool isStaticDecal = (fl0 & (1u << BSSP_DECAL)) != 0u;
		const bool wantParallax = (fl0 & kParallax) != 0u;
		const bool isEnvMapped = (fl0 & (1u << BSSP_ENVIRONMENT_MAPPING)) != 0u;
		const bool skipNorm = (fl1 & BSShaderProperty::Skip_Normal_Maps) != 0u;
		const bool isModelSpaceNorm = !skipNorm && ((fl0 & BSShaderProperty::Model_Space_Normals) != 0u);
		NiSourceTexture** const* tex = pp->ppTextures;
		if (!tex || !tex[0] || !*tex[0]) return false;
		if (((tex[3] && *tex[3]) && !wantParallax) || (!isEnvMapped && (tex[4] && *tex[4]))) return false;

		NiSourceTexture* diffuseTex = *tex[0];
		NiSourceTexture* rawNormTex = (tex[1] && *tex[1]) ? *tex[1] : nullptr;
		NiSourceTexture* rawGlowTex = (tex[2] && *tex[2]) ? *tex[2] : nullptr;
		if (HangsOnSkeleton(g)) return false;

		MaterialInfo matInfo = {};
		if (QueryMaterialOf) QueryMaterialOf(g, diffuseTex, false, matInfo);
		else if (SkipMaterialOf && SkipMaterialOf(g, diffuseTex)) matInfo.skip = true;
		// Keep coated, plant-wind, and material-skipped meshes on normal near GDW
		if (matInfo.skip || matInfo.plantWind || matInfo.coatTex != nullptr) return false;
		if (!isEnvMapped && (tex[5] && *tex[5]) && matInfo.metalMode != 2u) return false;

		const bool hasRmaos = (matInfo.rmaosTex != nullptr);
		const bool useEnvMap = isEnvMapped && matInfo.envLive && (!hasRmaos || !matInfo.rmaosMetalFromMap);
		const bool hasVColorInit = (fl1 & BSShaderProperty::Vertex_Colors) != 0u;
		UINT envCubeSlot = 0u;
		bool wantsLegacyEnv = false;
		if (isEnvMapped && !hasRmaos && !useEnvMap && sBindlessCubeReady && !EyeMesh::Is(pp) && tex[4] && *tex[4]) {
			wantsLegacyEnv = RegisterCubeSourceTexture(*tex[4], envCubeSlot);
		}
		// Keep legacy 0x248 cubemap pass only when neither _rmaos, FromGameData PBR, nor bindless cube handles it.
		outNeedsLegacyEnvPass = isEnvMapped && !hasRmaos && !useEnvMap && !wantsLegacyEnv;
		bool isParallax = false;
		if (!GpuWorldEligibility::ResolveParallaxState(wantParallax, false, isStaticDecal, (tex[3] && *tex[3]), isParallax))
			return false;

		UINT diffSlot = 0u, normSlot = 0u, glowSlot = 0u, rmaosSlot = 0u, envMaskSlot = 0u, parallaxSlot = 0u;
		if (!RegisterSourceTexture(diffuseTex, diffSlot)) return false;
		if (!skipNorm && rawNormTex && !RegisterSourceTexture(rawNormTex, normSlot)) return false;
		if (rawGlowTex && !RegisterSourceTexture(rawGlowTex, glowSlot)) return false;
		if (hasRmaos && !RegisterRawTexture(matInfo.rmaosTex, rmaosSlot)) return false;
		if (isParallax && !RegisterSourceTexture(*tex[3], parallaxSlot)) return false;
		if ((useEnvMap || wantsLegacyEnv || matInfo.metalMode == 2u) && tex[5] && *tex[5] && !RegisterSourceTexture(*tex[5], envMaskSlot)) return false;

		UInt32 bMeshes = kMeshBudgetCount, bBytes = kMeshBudgetBytes;
		const CachedMesh* mesh = GetOrUploadMesh(gd->m_pkBuffData, false, 0u, 0u, bMeshes, bBytes, true);
		if (!mesh || mesh->indexCount < 3u) return false;

		auto matDesc = MaterialResolver::BuildGpuDesc(matInfo.resolved, matInfo.globals, rmaosSlot, envMaskSlot, 0u);
		if (wantsLegacyEnv) {
			matDesc.flags |= MaterialResolver::kMatFlagLegacyEnv;
			matDesc.extSlot0 = envCubeSlot;
			matDesc.extSlot1 = hasVColorInit ? 2u : 0u;
			matDesc.extVal0  = std::clamp(pp->fEnvMapScale, 0.0f, 16.0f);
		}
		const UInt32 matIdx = AllocOuterMaterial(matDesc);
		if (matIdx == 0u && sOuterMatDescs.size() >= kMaxOuterMaterials) return false;

		const NiTransform& xf = g->m_worldTransform;
		const float sc = xf.scale;
		const auto& r = xf.rot.data;
		const float det =
			r[0][0] * (r[1][1] * r[2][2] - r[1][2] * r[2][1]) -
			r[0][1] * (r[1][0] * r[2][2] - r[1][2] * r[2][0]) +
			r[0][2] * (r[1][0] * r[2][1] - r[1][1] * r[2][0]);
		const NiStencilProperty* stencil = (const NiStencilProperty*)g->propertyState.m_spStencilProperty;
		const bool drawCw = stencil && stencil->GetDrawMode() == NiStencilProperty::DRAW_CW;
		const bool twoSided = (stencil && stencil->GetDrawMode() == NiStencilProperty::DRAW_BOTH) || (((det * sc) < 0.0f) != drawCw);
		const bool isSpecular = (fl0 & BSShaderProperty::Specular) != 0u;
		const bool ruleReflective = matInfo.hasRule && matInfo.ruleReflective;
		const UInt32 clampNi = *(const UInt32*)(prop + 0xD8);
		const bool clampU = (clampNi & 2u) == 0u;
		const bool clampV = (clampNi & 1u) == 0u;
		const bool hasVColor = (fl1 & BSShaderProperty::Vertex_Colors) != 0u;
		const bool noHighlight = QueryMaterialOf
			? matInfo.resolved.noHighlight
			: (CapturedNormals::NoHighlightFlag && CapturedNormals::PtCodesCompiled && !isSpecular && !useEnvMap && !hasRmaos && !ruleReflective);
		const float alphaRef = alphaTest
			? ((alphaTestFunc == 4u)
				? ((alpha->alphaTestRef >= 255u) ? 1.01f : ((float)alpha->alphaTestRef + 0.5f) / 255.0f)
				: ((float)alpha->alphaTestRef / 255.0f))
			: 0.0f;

		UInt32 flags = kFlagHasSun | kFlagIsExterior;
		if (twoSided)         flags |= kFlagTwoSided;
		if (alphaTest)        flags |= kFlagAlphaTest;
		if (isSpecular)       flags |= kFlagSpecular;
		if (clampU)           flags |= kFlagClampU;
		if (clampV)           flags |= kFlagClampV;
		if (noHighlight)      flags |= kFlagNoHighlight;
		if (hasVColor)        flags |= kFlagHasVColor;
		if (useEnvMap)        flags |= kFlagEnvMapped;
		if (glowSlot)         flags |= kFlagHasGlow;
		if (isParallax)       flags |= kFlagParallax;
		if (isStaticDecal)    flags |= kFlagDecal;
		if (isModelSpaceNorm) flags |= kFlagModelSpaceNorm;
		if (mesh->hasTangent) flags |= kFlagHasTangent;
		flags |= ((UInt32)(matInfo.matClass & 0xFu) << 8u);

		GpuWorldInstance inst = {};
		inst.row0[0] = r[0][0] * sc; inst.row0[1] = r[0][1] * sc; inst.row0[2] = r[0][2] * sc;
		inst.row0[3] = (float)((double)xf.pos.x - anchor[0]);
		inst.row1[0] = r[1][0] * sc; inst.row1[1] = r[1][1] * sc; inst.row1[2] = r[1][2] * sc;
		inst.row1[3] = (float)((double)xf.pos.y - anchor[1]);
		inst.row2[0] = r[2][0] * sc; inst.row2[1] = r[2][1] * sc; inst.row2[2] = r[2][2] * sc;
		inst.row2[3] = (float)((double)xf.pos.z - anchor[2]);
		inst.bmin[0] = mesh->bmin[0]; inst.bmin[1] = mesh->bmin[1]; inst.bmin[2] = mesh->bmin[2]; inst.bmin[3] = alphaRef;
		inst.bmax[0] = mesh->bmax[0]; inst.bmax[1] = mesh->bmax[1]; inst.bmax[2] = mesh->bmax[2]; inst.bmax[3] = 1.0f;
		inst.geom[0] = mesh->firstIndex;
		inst.geom[1] = mesh->indexCount;
		inst.geom[2] = mesh->vertexOffset;
		inst.geom[3] = flags;
		inst.tex[0]  = diffSlot;
		inst.tex[1]  = normSlot;
		inst.tex[2]  = glowSlot;
		inst.tex[3]  = isParallax ? parallaxSlot : (hasRmaos ? rmaosSlot : envMaskSlot);
		inst.matParams[0] = matInfo.roughMin;
		inst.matParams[1] = useEnvMap ? (std::clamp(pp->fEnvMapScale, 0.0f, 4.0f) * matInfo.envAmount) : matInfo.metal;
		const NiMaterialProperty* mat = (const NiMaterialProperty*)g->propertyState.m_spMaterialProperty;
		const float baseShine = std::clamp(mat ? mat->fShine : 10.0f, 2.0f, 2048.0f);
		const float packedShine = matInfo.replaceAuthored ? -baseShine : baseShine;
		if (mat) {
			const NiColor* extEmit = mat->pExternalEmittance;
			const NiColor baseEmit = (extEmit && (uintptr_t)extEmit > 0x10000u) ? *extEmit : mat->emit;
			const float emitScale = sUseHdr ? (sHdrEmitScale * mat->fEmitMult) : (glowSlot ? 1.0f : (std::min)(mat->fEmitMult, 1.0f));
			inst.matParams[2]  = baseEmit.r * emitScale;
			inst.matParams[3]  = baseEmit.g * emitScale;
			inst.matParams2[0] = baseEmit.b * emitScale;
		}
		inst.matParams2[1] = (float)matIdx;
		inst.matParams2[2] = packedShine;
		inst.matParams2[3] = matInfo.roughMax;

		std::memcpy(outRaw.data, &inst, sizeof(GpuWorldInstance));
		outIdxCount = mesh->indexCount;
		outSpec = isSpecular;
		outHasRmaos = hasRmaos || useEnvMap || wantsLegacyEnv; // carries skipEnvPass for ClaimCompanionPasses
		outCastsShadow = !isStaticDecal;
		if (outTexSlots) {
			outTexSlots[0] = diffSlot;
			outTexSlots[1] = normSlot;
			outTexSlots[2] = glowSlot;
			outTexSlots[3] = rmaosSlot;
			outTexSlots[4] = envMaskSlot;
			outTexSlots[5] = parallaxSlot;
		}
		return true;
	}

	bool TryClaimPass(const UInt8* pass, UInt16 passId, UInt32& budgetMeshes, UInt32& budgetBytes, const bool isExterior) {
		if (!pass || !pass[7]) return FailPass(FbNotFirstPass); // require first-pass
		const UInt8* geometryPtr = *(const UInt8* const*)pass;
		if (!geometryPtr) return FailPass(FbNotFirstPass);

		const UInt32 vt = *(const UInt32*)geometryPtr;
		if (vt != kVtblTriShape && vt != kVtblTriStrips) return FailPass(FbGeomType);

		NiGeometry* g = (NiGeometry*)geometryPtr;
		NiSkinInstance* skin = g->skinInstance;
		const bool isSkinned = (skin != nullptr);

		const NiGeometryData* gd = g->geomData;
		const UInt32 dvt = gd ? *(const UInt32*)gd : 0u;
		if (dvt != kVtblTriShapeData && dvt != kVtblTriStripsData) return FailPass(FbGeomType);

		const UInt8* prop = (const UInt8*)g->propertyState.m_spShadeProperty;
		const UInt32 propVt = prop ? *(const UInt32*)prop : 0u;
		const UInt32 shaderVt = g->shader ? *(const UInt32*)g->shader : 0u;
		if (sRing0Active && !isSkinned && prop && (propVt == kVtblPPLighting || propVt == kVtblLighting30Prop || propVt == kVtblSpeedTreeBranchProp)) {
			if (const Ring0World::OwnedInfo* r0 = Ring0World::LookupOwned(g)) {
				const BSShaderPPLightingProperty* pp0 = (const BSShaderPPLightingProperty*)prop;
				Ring0Classifier::TransformSnapshot curSnap = {};
				curSnap.px = g->m_worldTransform.pos.x;
				curSnap.py = g->m_worldTransform.pos.y;
				curSnap.pz = g->m_worldTransform.pos.z;
				curSnap.rx = g->m_worldTransform.rot.data[0][0];
				curSnap.ry = g->m_worldTransform.rot.data[1][1];
				curSnap.rz = g->m_worldTransform.rot.data[2][2];
				curSnap.scale = g->m_worldTransform.scale;
				// GDW-02: Also verify shadeProp, shader, ulFlags[0..1], fDepthBias, and alphaPtr on the Ring-0 fast path.
				if (pp0->fAlpha >= 0.999f && pp0->fFadeAlpha >= 0.999f &&
					prop == r0->shadeProp && g->shader == r0->shader &&
					pp0->ulFlags[0] == r0->ulFlags0 && pp0->ulFlags[1] == r0->ulFlags1 &&
					pp0->fDepthBias == r0->fDepthBias && g->propertyState.m_spAlphaProperty == r0->alphaPtr &&
					gd == r0->gd && gd->m_pkBuffData == r0->bd &&
					!Ring0Classifier::HasTransformChanged(curSnap, r0->snap)) {
					if (!DeferredRenderer::Marked(g, true)) return FailPass(FbCapOrMark);
					if (DeferredRenderer::PlainOf)
						*DeferredRenderer::PlainOf = !r0->isSpecular && !DeferredRenderer::SheenCompiled();
					sClaimedPasses.Insert(pass);
					ClaimCompanionPasses(g, pp0, r0->hasRmaos);
					if (passId >= 0xD7u && passId <= 0xFAu) sClaimedAdGeom.Insert(g);
					if (passId >= 0x17Fu && passId <= 0x1BAu) sClaimedL30Geom.Insert(g);
					if (r0->refFid && OuterRingLod::IsRefCoveredByOuter(r0->refFid))
						OuterRingLod::NotifyNearRefDrawn(r0->refFid);
					sRing0Claimed++;
					sClaimedCount++;
					if (isExterior) sHasSunClaimed = true;
					return true;
				}
				Ring0World::DemoteByGeom(g);
			}
		}
		const bool isSkinShader = (shaderVt == GpuWorldEligibility::kVtblSkinShader);
		bool skinAllowed = false;
		if (isSkinShader) {
			DeferredSkin::Refresh();
			const SkinShaders* skinSh = TheShaderManager ? TheShaderManager->Shaders.Skin : nullptr;
			const BSShaderProperty* sp0 = (const BSShaderProperty*)prop;
			// Phase 6: allow static-VB skinned SkinShader body/arm/hand meshes carrying FaceGen (0x400) for fg0/fg1
			// skin-tone tinting; facial meshes (FaceGen*, BSFaceGenNiNode, VOLATILE, controller, D3DUSAGE_DYNAMIC) are
			// rejected immediately below by IsCpuMorphedGeometry and GetOrUploadMesh.
			skinAllowed = DeferredSkin::Live && DeferredRenderer::GBufferV2() &&
				skinSh && skinSh->Active() && skinSh->DebugView == 0 &&
				sp0 && (sp0->ulFlags[0] & BSShaderProperty::Hair) == 0u &&
				(sp0->ulFlags[0] & (1u << BSSP_DYNAMIC_DECAL)) == 0u &&
				(sp0->ulFlags[0] & (1u << BSSP_DECAL)) == 0u;
		}
		const bool okShader = GpuWorldEligibility::IsClaimableWorldShader(propVt, shaderVt, sObjDisplaceLive, isSkinned, skinAllowed);
		if (!okShader) {
			static UInt32 sLoggedShaderSamples = 0;
			if (sLoggedShaderSamples < 12u) {
				sLoggedShaderSamples++;
				Logger::Log("GPU DRIVEN WORLD shaderSample: '%s' pass=0x%X prop=0x%08X shader=0x%08X",
					g->m_pcName ? g->m_pcName : "?", (unsigned)passId, propVt, shaderVt);
			}
			RecordUnclaimed(passId, pass);
			return FailPass(FbShaderProp);
		}

		const BSShaderPPLightingProperty* pp = (const BSShaderPPLightingProperty*)prop;
		const UInt32 curFl0 = pp->ulFlags[0];
		const UInt32 curFl1 = pp->ulFlags[1];
		const UInt32 fl0 = curFl0;
		const UInt32 fl1 = curFl1;

		// Phase 5: cheap alpha/flag/FaceGen rejections BEFORE touching sGeoClaimCache or SEH SafeResolveGeometryRefFid.
		if (pp->fAlpha < 0.999f || pp->fDepthBias != 0.0f) return FailPass(FbAlphaBias);

		const NiAlphaProperty* alpha = g->propertyState.m_spAlphaProperty;
		if (alpha && (alpha->flags & NiAlphaProperty::ALPHA_BLEND_MASK)) return FailPass(FbAlphaBias);
		UInt16 alphaTestFunc = 0u;
		const bool alphaTest = alpha && (alpha->flags & NiAlphaProperty::TEST_ENABLE_MASK) != 0u;
		if (alphaTest) {
			alphaTestFunc = (UInt16)((alpha->flags >> 10) & 7u);
			if (alphaTestFunc != 4u && alphaTestFunc != 6u) return FailPass(FbAlphaBias);
		}
		const float alphaRef = alphaTest
			? ((alphaTestFunc == 4u)
				? ((alpha->alphaTestRef >= 255u) ? 1.01f : ((float)alpha->alphaTestRef + 0.5f) / 255.0f)
				: ((float)alpha->alphaTestRef / 255.0f))
			: 0.0f;

		if (GpuWorldEligibility::RequiresNifZStateFlags(propVt) &&
			((fl0 & 0x80000000u) == 0u || (fl1 & 0x00000001u) == 0u)) return FailPass(FbZState); // require ZBuffer_Test & ZBuffer_Write

		constexpr UInt32 kSpecialEnv = (1u << BSSP_EYE_ENVIRONMENT_MAPPING) | (1u << BSSP_WINDOW_ENVIRONMENT_MAPPING);
		constexpr UInt32 kParallax = BSShaderProperty::Parallax_Shader | BSShaderProperty::Parallax_Occlusion;
		constexpr UInt32 kDecal = (1u << BSSP_DECAL) | (1u << BSSP_DYNAMIC_DECAL);
		constexpr UInt32 kOtherSkipFlags0 =
			BSShaderProperty::Model_Space_Normals | BSShaderProperty::FaceGen | BSShaderProperty::Hair | BSShaderProperty::Landscape | BSShaderProperty::Tree_Billboard |
			0x00000002u | 0x00000008u | 0x00080000u |
			(1u << BSSP_REFRACTION) | (1u << BSSP_FIRE_REFRACTION);
		if (fl0 & kSpecialEnv) return FailPass(FbEnvMap);
		const bool wantParallax = (fl0 & kParallax) != 0u;
		const bool isDynDecal = (fl0 & (1u << BSSP_DYNAMIC_DECAL)) != 0u;
		const bool hasDecal = (fl0 & (1u << BSSP_DECAL)) != 0u;
		if (isDynDecal || (isSkinned && hasDecal)) return FailPass(FbDecal);
		const bool isStaticDecal = !isSkinned && hasDecal;
		if (wantParallax && (isSkinned || isStaticDecal)) return FailPass(FbParallax);
		// Keep live CPU-morphed FaceGen / VOLATILE / FaceGen* / BSFaceGenNiNode sub-meshes (lip-sync, blinking, expressions) on D3D9,
		// while allowing:
		//  1) static-VB skinned SkinShader body/arm/hand meshes using FaceGen (0x400) for fg0/fg1 tinting (Phase 6),
		//  2) static-VB non-Hair rigid FaceGenAccessory meshes (glasses/earrings),
		//  3) NVActorPerf-frozen distant FaceGenFace heads (automatic 0-frame D3D9 fallback when unfrozen).
		const bool hasFaceGenFlag = (curFl0 & BSShaderProperty::FaceGen) != 0u;
		// GDW-04: Walk BSFaceGenNiNode ancestor on candidate non-SkinShader/flagless meshes too (not only isSkinShader && hasFaceGenFlag).
		const bool isFaceGenPrefix = g->m_pcName && (_strnicmp(g->m_pcName, "facegen", 7) == 0);
		const bool checkFgAncestor = (isSkinShader && hasFaceGenFlag) ||
			(!isFaceGenPrefix && (curFl0 & BSShaderProperty::Landscape) == 0u && g->m_parent != nullptr);
		const NiNode* fgNode = checkFgAncestor ? FindFaceGenNodeAncestor(g) : nullptr;
		const bool frozenFaceGen = (fgNode != nullptr) && sActorPerfIsFaceGenFrozen && sActorPerfIsFaceGenFrozen(fgNode);
		const bool allowFaceGenSkinTint = isSkinShader && (isSkinned || frozenFaceGen);
		const bool allowStaticFaceGenAcc = !isSkinShader && !hasFaceGenFlag &&
			((curFl0 & BSShaderProperty::Hair) == 0u) && (g->m_controller == nullptr);
		if (GpuWorldEligibility::IsCpuMorphedGeometry(curFl0, gd->m_usDirtyFlags, g->m_pcName,
			allowFaceGenSkinTint, fgNode != nullptr, g->m_controller != nullptr,
			frozenFaceGen, allowStaticFaceGenAcc))
			return FailPass(FbOtherFlags);
		UInt32 otherSkip0 = isSkinned
			? (kOtherSkipFlags0 & ~0x00000002u)
			: (kOtherSkipFlags0 & ~BSShaderProperty::Model_Space_Normals);
		if (allowFaceGenSkinTint) otherSkip0 &= ~BSShaderProperty::FaceGen;
		if (shaderVt == kVtblShadowLight || shaderVt == kVtblParallaxShader) otherSkip0 &= ~0x00000008u; // opaque Vertex_Alpha (!ALPHA_BLEND_MASK && fAlpha>=0.999)
		if (fl0 & otherSkip0) {
			const UInt32 hit0 = fl0 & otherSkip0;
			RecordSkipFlagBits(hit0, sSkipFl0Bits);
			static UInt32 sLoggedFl0Samples = 0;
			if ((hit0 & 0x00080000u) && sLoggedFl0Samples < 8u) {
				sLoggedFl0Samples++;
				NiSourceTexture** const* t = pp->ppTextures;
				Logger::Log("GPU DRIVEN WORLD flagSample: '%s' pass=0x%X fl0=0x%08X fl1=0x%08X tex=[%d,%d,%d,%d,%d,%d]",
					g->m_pcName ? g->m_pcName : "?", (unsigned)passId, (unsigned)fl0, (unsigned)fl1,
					(t[0] && *t[0]) ? 1 : 0, (t[1] && *t[1]) ? 1 : 0, (t[2] && *t[2]) ? 1 : 0,
					(t[3] && *t[3]) ? 1 : 0, (t[4] && *t[4]) ? 1 : 0, (t[5] && *t[5]) ? 1 : 0);
			}
			return FailPass(FbOtherFlags);
		}

		// Skip LOD_Landscape (0x2), LOD_Building (0x4), Billboard_and_Envmap_Light_Fade (0x2000),
		// Wireframe (0x10000), VATS_Selection (0x20000), Premult_Alpha (0x80000), Alpha_Decal (0x200000).
		constexpr UInt32 kSkipFlags1 =
			0x00000002u | 0x00000004u | 0x00002000u | 0x00010000u | 0x00020000u | 0x00080000u | 0x00200000u;
		if (fl1 & kSkipFlags1) {
			RecordSkipFlagBits(fl1 & kSkipFlags1, sSkipFl1Bits);
			return FailPass(FbOtherFlags);
		}

		const NiGeometryBufferData* curBd = gd->m_pkBuffData;
		const void* curParent = g->m_parent;
		GeoClaimCacheEntry& ce = sGeoClaimCache.FindOrInsert(g);
		if (ce.gd != gd || ce.buffData != curBd || ce.shade != prop || ce.shader != g->shader ||
			ce.parent != curParent || ce.fl0 != curFl0 || ce.fl1 != curFl1 || ce.isSkinned != isSkinned) {
			ce = {};
			ce.gd = gd;
			ce.buffData = curBd;
			ce.shade = prop;
			ce.shader = g->shader;
			ce.parent = curParent;
			ce.fl0 = curFl0;
			ce.fl1 = curFl1;
			ce.isSkinned = isSkinned;
		}
		UInt32 outerRefFid = 0u;
		if (isExterior && !isSkinned && OuterRingLod::HasRenderableData()) {
			if (!ce.hasOuterRef) {
				ce.outerRefFid = SafeResolveGeometryRefFid(g);
				ce.hasOuterRef = true;
			}
			outerRefFid = ce.outerRefFid;
		}
		const bool outerCovered = (outerRefFid != 0u) && OuterRingLod::IsRefCoveredByOuter(outerRefFid);
		// GDW-13: Completely dissolved (< 1/255) non-alpha-blended meshes draw 0 pixels; skip cleanly without D3D9 fallback.
		if (!outerCovered && pp->fFadeAlpha < 0.004f) {
			sClaimedPasses.Insert(pass);
			return true;
		}
		if (!outerCovered && pp->fFadeAlpha < 0.01f) return FailPass(FbAlphaBias);

		const bool isEnvMapped = (fl0 & (1u << BSSP_ENVIRONMENT_MAPPING)) != 0u;
		const bool skipNorm = (fl1 & BSShaderProperty::Skip_Normal_Maps) != 0u;
		const bool isModelSpaceNorm = !isSkinned && !skipNorm && ((fl0 & BSShaderProperty::Model_Space_Normals) != 0u);

		// Allow diffuse tex[0], normal tex[1], glow tex[2], and (when env-mapped or MetalMode::Mask) cube tex[4] + _m mask tex[5]
		NiSourceTexture** const* tex = pp->ppTextures;
		if (!tex[0] || !*tex[0]) {
			static UInt32 sLoggedNoTex0Samples = 0;
			if (sLoggedNoTex0Samples < 6u) {
				sLoggedNoTex0Samples++;
				Logger::Log("GPU DRIVEN WORLD shaderSample(noTex0): '%s' pass=0x%X fl0=0x%08X fl1=0x%08X",
					g->m_pcName ? g->m_pcName : "?", (unsigned)passId, (unsigned)fl0, (unsigned)fl1);
			}
			return FailPass(FbShaderProp);
		}
		if (((tex[3] && *tex[3]) && !wantParallax) || (!isEnvMapped && (tex[4] && *tex[4]))) return FailPass(FbMultiTex);

		NiSourceTexture* diffuseTex = *tex[0];
		NiSourceTexture* rawNormTex = (tex[1] && *tex[1]) ? *tex[1] : nullptr;
		NiSourceTexture* rawGlowTex = (tex[2] && *tex[2]) ? *tex[2] : nullptr;
		const bool isPathAlphaFoliage = alphaTest && !isSkinned && !isStaticDecal &&
			AlphaCoverageMips::IsFoliageTexture(diffuseTex, diffuseTex->ddsPath1, sInnerFrameSeq);
		if (!isSkinned && !(fl0 & BSShaderProperty::Landscape) && TheRenderManager && TheRenderManager->device) {
			const float dx = (float)((double)g->m_worldTransform.pos.x - sCamOrigin[0]);
			const float dy = (float)((double)g->m_worldTransform.pos.y - sCamOrigin[1]);
			const float dz = (float)((double)g->m_worldTransform.pos.z - sCamOrigin[2]);
			const float distSq = dx * dx + dy * dy + dz * dz;
			if (!isPathAlphaFoliage)
				TextureOffload::ObserveWorldTexture(TheRenderManager->device, diffuseTex, distSq);
			if (!skipNorm && rawNormTex) TextureOffload::ObserveWorldTexture(TheRenderManager->device, rawNormTex, distSq);
			if (rawGlowTex) TextureOffload::ObserveWorldTexture(TheRenderManager->device, rawGlowTex, distSq);
			if (tex[3] && *tex[3]) TextureOffload::ObserveWorldTexture(TheRenderManager->device, *tex[3], distSq);
		}
		bool hangsOnSkeleton = false;
		MaterialInfo matInfo = {};
		if (ce.hasMatInfo && ce.diff == diffuseTex) {
			hangsOnSkeleton = ce.hangsOnSkeleton;
			matInfo = ce.matInfo;
			if ((matInfo.rmaosTex || matInfo.coatTex) && TouchRmaosOf)
				TouchRmaosOf(diffuseTex);
		} else {
			hangsOnSkeleton = HangsOnSkeleton(g);
			if (QueryMaterialOf) {
				QueryMaterialOf(g, diffuseTex, hangsOnSkeleton, matInfo);
			} else {
				if (SkipMaterialOf && SkipMaterialOf(g, diffuseTex)) matInfo.skip = true;
				if (hangsOnSkeleton || isSkinned) matInfo.skip = true;
			}
			if (!(matInfo.skip && matInfo.skipSub == 1u)) {
				ce.diff = diffuseTex;
				ce.hangsOnSkeleton = hangsOnSkeleton;
				ce.matInfo = matInfo;
				ce.hasMatInfo = true;
			}
		}
		if (matInfo.skip) {
			if (matInfo.skipSub < 7u) sSkipMatSub[matInfo.skipSub]++;
			return FailPass(FbSkipMaterial);
		}
		if (!isEnvMapped && (tex[5] && *tex[5]) && matInfo.metalMode != 2u) return FailPass(FbMultiTex);

		if (sInstances.size() >= kMaxInstances) return FailPass(FbCapOrMark);

		// Validate skinning data & bone transforms BEFORE registering/uploading meshes or marking
		SkinnedPrep skinPrep;
		if (isSkinned) {
			if (!PrepareSkinnedPartitions(skin, sCamOrigin, true, skinPrep)) return FailPass(FbSkinned);
			if (sInstances.size() + skinPrep.partCount > kMaxInstances) return FailPass(FbCapOrMark);
			if ((sBones.size() / 12u) + skinPrep.totalBones > kMaxBones) return FailPass(FbCapOrMark);
		}

		const bool useAlphaCovMip = alphaTest && !isSkinned && !isStaticDecal &&
			(isPathAlphaFoliage || matInfo.plantWind || matInfo.matClass == 5u);
		UINT diffSlot = 0;
		if (useAlphaCovMip) {
			if (!RegisterAlphaCoverageTexture(diffuseTex, alphaRef, false, diffSlot)) return FailPass(FbTexReg);
		} else {
			if (!RegisterSourceTexture(diffuseTex, diffSlot)) return FailPass(FbTexReg);
		}

		UINT normSlot = 0;
		if (!skipNorm) {
			NiSourceTexture* normTex = (tex[1] && *tex[1])
				? *tex[1]
				: *(NiSourceTexture* const*)((fl0 & 0x80u) ? kDefaultNormalGloss : kDefaultNormalMap);
			if (normTex && !RegisterSourceTexture(normTex, normSlot)) return FailPass(FbTexReg);
		}

		UINT glowSlot = 0;
		if (tex[2] && *tex[2]) {
			if (!RegisterSourceTexture(*tex[2], glowSlot)) return FailPass(FbTexReg);
		}

		const bool hasRmaos = !isSkinShader && (matInfo.rmaosTex != nullptr);
		const bool hasCoat  = !isSkinShader && (matInfo.coatTex != nullptr);
		const bool useEnvMap = !isSkinShader && isEnvMapped && matInfo.envLive && (!hasRmaos || !matInfo.rmaosMetalFromMap);
		UINT envCubeSlot = 0u;
		bool wantsLegacyEnv = false;
		// Phase 6: GW_MAT_LEGACY_ENV in GpuWorld.frag is 100% world-space (matches EnvTemplate.hlsl SKIN),
		// so skinned chrome/metal/sunglasses meshes can also absorb their 0x248 BSSM_2x_ENVMAP pass into GDW.
		if (!isSkinShader && isEnvMapped && !hasRmaos && !useEnvMap && sBindlessCubeReady && !EyeMesh::Is(pp) && tex[4] && *tex[4]) {
			wantsLegacyEnv = RegisterCubeSourceTexture(*tex[4], envCubeSlot);
		}
		const bool isFaceGen = isSkinShader && ((fl0 & BSShaderProperty::FaceGen) != 0u);
		UINT fg0Slot = 0u, fg1Slot = 0u;
		bool hasFaceGenMaps = false;
		if (isFaceGen) {
			NiSourceTexture* fg0 = (tex[0] && tex[0][1]) ? tex[0][1] : nullptr;
			NiSourceTexture* fg1 = (tex[1] && tex[1][1]) ? tex[1][1] : nullptr;
			if (!fg0 || !fg1) return FailPass(FbMultiTex);
			if (!RegisterSourceTexture(fg0, fg0Slot) || !RegisterSourceTexture(fg1, fg1Slot)) return FailPass(FbTexReg);
			hasFaceGenMaps = true;
		}
		bool isParallax = false;
		if (!GpuWorldEligibility::ResolveParallaxState(wantParallax, isSkinned, isStaticDecal, (tex[3] && *tex[3]), isParallax))
			return FailPass(FbParallax);
		UINT rmaosSlot = 0u;
		UINT envMaskSlot = 0u;
		UINT parallaxSlot = 0u;
		UINT coatSlot = 0u;
		if (hasRmaos) {
			if (!RegisterRawTexture(matInfo.rmaosTex, rmaosSlot)) return FailPass(FbTexReg);
		}
		if (hasCoat) {
			if (!RegisterRawTexture(matInfo.coatTex, coatSlot)) return FailPass(FbTexReg);
		}
		if (isParallax) {
			if (!RegisterSourceTexture(*tex[3], parallaxSlot)) return FailPass(FbTexReg);
		}
		if ((useEnvMap || wantsLegacyEnv || matInfo.metalMode == 2u) && tex[5] && *tex[5]) {
			if (!RegisterSourceTexture(*tex[5], envMaskSlot)) return FailPass(FbTexReg);
		}

		CachedMesh* rigidMesh = nullptr;
		if (!isSkinned) {
			// GDW-04: On unfrozen->frozen FaceGen transition (>2 frames unseen frozen), invalidate cached VB so
			// CPU-morphed expressions re-upload freshly instead of serving stale sMeshCache vertices.
			if (frozenFaceGen && curBd) {
				auto fgit = sFrozenFaceGenLastFrame.find(curBd);
				const bool newlyFrozen = (fgit == sFrozenFaceGenLastFrame.end()) || ((UInt32)(sInnerFrameSeq - fgit->second) > 2u);
				sFrozenFaceGenLastFrame[curBd] = sInnerFrameSeq;
				if (newlyFrozen) {
					ce.cachedMesh = nullptr;
					for (auto mit = sMeshCache.begin(); mit != sMeshCache.end(); ) {
						if (mit->first.data == curBd) {
							if (mit->second.vertCount > 0u && mit->second.indexCount > 0u) {
								const UInt32 iCnt = mit->second.allocIndexCount ? mit->second.allocIndexCount : mit->second.indexCount;
								sRetiredMeshSpans.push_back({ mit->second.vertexOffset, mit->second.vertCount, mit->second.firstIndex, iCnt, sInnerFrameSeq + 6u });
								sRetiredVerts += mit->second.vertCount;
								sRetiredIndices += iCnt;
							}
							mit = sMeshCache.erase(mit);
							InvalidateMeshFrontCache();
							sMeshPoolEpoch++;
						} else {
							++mit;
						}
					}
				}
			}
			if (!frozenFaceGen && ce.cachedMesh && ce.meshEpoch == sMeshPoolEpoch && ce.gd == gd && ce.buffData == curBd) {
				rigidMesh = ce.cachedMesh;
				rigidMesh->lastUsedFrame = sInnerFrameSeq;
				rigidMesh->lastMainFrame = sInnerFrameSeq;
			} else if (!frozenFaceGen && ce.meshMissFrame == sInnerFrameSeq && ce.gd == gd && ce.buffData == curBd) {
				return FailPass(FbMesh);
			} else {
				const CachedMesh* cm = GetOrUploadMesh(gd->m_pkBuffData, false, 0u, 0u, budgetMeshes, budgetBytes, true);
				rigidMesh = const_cast<CachedMesh*>(cm);
				if (!frozenFaceGen) {
					ce.cachedMesh = rigidMesh;
					ce.meshEpoch = sMeshPoolEpoch;
					ce.meshMissFrame = rigidMesh ? 0u : sInnerFrameSeq;
				}
			}
			if (!rigidMesh) return FailPass(FbMesh);
		} else {
			for (UInt32 i = 0; i < skinPrep.partCount; i++) {
				const NiSkinPartition::Partition* part = skinPrep.parts[i];
				skinPrep.meshes[i] = GetOrUploadMesh(part->BuffData, true, part->Bones, part->BonesPerVertex ? part->BonesPerVertex : 4u, budgetMeshes, budgetBytes, true);
				if (!skinPrep.meshes[i]) return FailPass(FbMesh);
			}
		}

		const NiTransform& xf = g->m_worldTransform;
		const float sc = xf.scale;
		const auto& r = xf.rot.data;
		const float det =
			r[0][0] * (r[1][1] * r[2][2] - r[1][2] * r[2][1]) -
			r[0][1] * (r[1][0] * r[2][2] - r[1][2] * r[2][0]) +
			r[0][2] * (r[1][0] * r[2][1] - r[1][1] * r[2][0]);

		const NiStencilProperty* stencil = (const NiStencilProperty*)g->propertyState.m_spStencilProperty;
		const bool drawCw = stencil && stencil->GetDrawMode() == NiStencilProperty::DRAW_CW;
		const bool flippedWinding = isSkinned ? drawCw : (((det * sc) < 0.0f) != drawCw);
		const bool twoSided = (stencil && stencil->GetDrawMode() == NiStencilProperty::DRAW_BOTH) || flippedWinding;

		const auto* rpv = (const PointShadowForward::RenderPassView*)pass;
		const bool hasDirLight = (passId != 0xCAu && passId != 0xD1u) &&
			rpv->numLights > 0u && rpv->lights && rpv->lights[0] && !rpv->lights[0]->bPointLight;
		const bool hasSun = isExterior || (DeferredSun::Live && hasDirLight);
		const bool isSpecular = (fl0 & BSShaderProperty::Specular) != 0u;
		const bool ruleReflective = matInfo.hasRule && matInfo.ruleReflective;

		const UInt32 clampNi = *(const UInt32*)(prop + 0xD8);
		const bool clampU = (clampNi & 2u) == 0u;
		const bool clampV = (clampNi & 1u) == 0u;
		const bool hasVColor = (fl1 & BSShaderProperty::Vertex_Colors) != 0u;
		const bool noHighlight = isSkinShader ? false : (QueryMaterialOf
			? matInfo.resolved.noHighlight
			: (CapturedNormals::NoHighlightFlag && CapturedNormals::PtCodesCompiled && !isSpecular && !useEnvMap && !hasRmaos && !ruleReflective));

		UInt32 baseFlags = 0u;
		if (twoSided)    baseFlags |= kFlagTwoSided;
		if (alphaTest)   baseFlags |= kFlagAlphaTest;
		if (isSpecular)  baseFlags |= kFlagSpecular;
		if (hasSun)      baseFlags |= kFlagHasSun;
		if (clampU)      baseFlags |= kFlagClampU;
		if (clampV)      baseFlags |= kFlagClampV;
		if (noHighlight) baseFlags |= kFlagNoHighlight;
		if (hasVColor)   baseFlags |= kFlagHasVColor;
		if (isExterior)      baseFlags |= kFlagIsExterior;
		if (useEnvMap)       baseFlags |= kFlagEnvMapped;
		if (glowSlot)        baseFlags |= kFlagHasGlow;
		if (isParallax)      baseFlags |= kFlagParallax;
		if (isStaticDecal)   baseFlags |= kFlagDecal;
		if (isModelSpaceNorm)baseFlags |= kFlagModelSpaceNorm;
		const UInt8 instMatClass = isSkinShader ? 6u : ((useAlphaCovMip && matInfo.matClass == 1u) ? 5u : matInfo.matClass);
		baseFlags |= ((UInt32)(instMatClass & 0xFu) << 8u);

		GpuWorldInstance inst = {};
		inst.bmin[3] = alphaRef;
		inst.bmax[3] = outerCovered ? 1.0f : std::clamp(pp->fFadeAlpha, 0.0f, 1.0f);

		inst.tex[0] = diffSlot;
		inst.tex[1] = normSlot;
		inst.tex[2] = glowSlot;
		inst.tex[3] = isParallax ? parallaxSlot : (hasRmaos ? rmaosSlot : envMaskSlot);

		inst.matParams[0] = matInfo.roughMin;
		inst.matParams[1] = useEnvMap ? (std::clamp(pp->fEnvMapScale, 0.0f, 4.0f) * matInfo.envAmount) : matInfo.metal;
		const float packedMatIdx = 0.0f;

		const NiMaterialProperty* mat = (const NiMaterialProperty*)g->propertyState.m_spMaterialProperty;
		const float baseShine = std::clamp(mat ? mat->fShine : 10.0f, 2.0f, 2048.0f);
		const float packedShine = matInfo.replaceAuthored ? -baseShine : baseShine;
		if (mat) {
			const NiColor* extEmit = mat->pExternalEmittance;
			const NiColor baseEmit = (extEmit && (uintptr_t)extEmit > 0x10000u) ? *extEmit : mat->emit;
			const float emitScale = sUseHdr ? (sHdrEmitScale * mat->fEmitMult) : (glowSlot ? 1.0f : (std::min)(mat->fEmitMult, 1.0f));
			inst.matParams[2]  = baseEmit.r * emitScale;
			inst.matParams[3]  = baseEmit.g * emitScale;
			inst.matParams2[0] = baseEmit.b * emitScale;
			inst.matParams2[1] = packedMatIdx;
			inst.matParams2[2] = packedShine;
		} else {
			inst.matParams2[1] = packedMatIdx;
			inst.matParams2[2] = packedShine;
		}
		if (isSkinShader) {
			// UNOFFICIAL 2026-12-27: Automatic per-actor Head-to-Body Skin Color Matching (GpuWorld.frag isSkin reads matParams.zw + matParams2.x).
			float bodyMatch[3] = { 1.0f, 1.0f, 1.0f };
			if (!ce.hasOuterRef) {
				ce.outerRefFid = SafeResolveGeometryRefFid(g);
				ce.hasOuterRef = true;
			}
			if (ce.outerRefFid != 0u) {
				if (SkinBodyMatch::IsHeadGeometry(g, pp)) {
					SkinBodyMatch::ObserveHead(ce.outerRefFid, pp);
				} else {
					const SkinShaders* skinSh = TheShaderManager ? TheShaderManager->Shaders.Skin : nullptr;
					const float strength = skinSh ? skinSh->MatchBodyToHead : 0.85f;
					SkinBodyMatch::ComputeBodyTint(ce.outerRefFid, pp, strength, bodyMatch);
				}
			}
			inst.matParams[2]  = bodyMatch[0];
			inst.matParams[3]  = bodyMatch[1];
			inst.matParams2[0] = bodyMatch[2];
		}
		inst.matParams2[3] = matInfo.roughMax;

		float plantC[24] = {};
		const bool hasPlantWind = (!isSkinned && !isParallax && !isStaticDecal && matInfo.plantWind) ? PlantWind::ComputeParams(g, diffuseTex, plantC) : false;
		const UInt32 curBones = (UInt32)(sBones.size() / 12u);
		const UInt32 alignedBones = (curBones + 1u) & ~1u;
		if (hasPlantWind && (alignedBones + 2u > kMaxBones || (alignedBones >> 1u) > 0x1FFFu))
			return FailPass(FbCapOrMark);

		// Mark claimed object and allocate inner material only after all early fallbacks succeed
		if (!DeferredRenderer::Marked(g, true)) return FailPass(FbCapOrMark);
		auto matDesc = MaterialResolver::BuildGpuDesc(matInfo.resolved, matInfo.globals, rmaosSlot, envMaskSlot, coatSlot);
		if (isSkinShader) {
			matDesc.flags |= MaterialResolver::kMatFlagSkin;
			if (hasFaceGenMaps) {
				matDesc.flags |= MaterialResolver::kMatFlagFaceGen;
				matDesc.extSlot0 = fg0Slot;
				matDesc.extSlot1 = fg1Slot;
			}
		} else if (wantsLegacyEnv) {
			matDesc.flags |= MaterialResolver::kMatFlagLegacyEnv;
			matDesc.extSlot0 = envCubeSlot;
			matDesc.extSlot1 = hasVColor ? 2u : 0u;
			matDesc.extVal0  = std::clamp(pp->fEnvMapScale, 0.0f, 16.0f);
		}
		inst.matParams2[1] = (float)AllocInnerMaterial(matDesc);
		if (DeferredRenderer::PlainOf)
			*DeferredRenderer::PlainOf = !isSpecular && !DeferredRenderer::SheenCompiled();
		const bool useGdwMotion = ObjectMotion::Live && IsMotionFastPathReady();

		if (!isSkinned) {
			UInt32 plantFlags = 0u;
			float boundPad = 0.0f;
			if (hasPlantWind) {
				if (sBones.size() < (size_t)alignedBones * 12u)
					sBones.resize((size_t)alignedBones * 12u, 0.0f);
				sBones.insert(sBones.end(), plantC, plantC + 24);
				plantFlags = kFlagPlantWind | (((alignedBones >> 1u) & 0x1FFFu) << 17u);
				boundPad = (fabsf(plantC[1]) + fabsf(plantC[2]) + 4.0f) / (std::max)(fabsf(sc), 0.1f);
			}
			inst.row0[0] = xf.rot.data[0][0] * sc; inst.row0[1] = xf.rot.data[0][1] * sc; inst.row0[2] = xf.rot.data[0][2] * sc;
			inst.row0[3] = (float)((double)xf.pos.x - sCamOrigin[0]);
			inst.row1[0] = xf.rot.data[1][0] * sc; inst.row1[1] = xf.rot.data[1][1] * sc; inst.row1[2] = xf.rot.data[1][2] * sc;
			inst.row1[3] = (float)((double)xf.pos.y - sCamOrigin[1]);
			inst.row2[0] = xf.rot.data[2][0] * sc; inst.row2[1] = xf.rot.data[2][1] * sc; inst.row2[2] = xf.rot.data[2][2] * sc;
			inst.row2[3] = (float)((double)xf.pos.z - sCamOrigin[2]);

			inst.bmin[0] = rigidMesh->bmin[0] - boundPad; inst.bmin[1] = rigidMesh->bmin[1] - boundPad; inst.bmin[2] = rigidMesh->bmin[2] - boundPad;
			inst.bmax[0] = rigidMesh->bmax[0] + boundPad; inst.bmax[1] = rigidMesh->bmax[1] + boundPad; inst.bmax[2] = rigidMesh->bmax[2] + boundPad;

			inst.geom[0] = rigidMesh->firstIndex;
			inst.geom[1] = rigidMesh->indexCount;
			inst.geom[2] = rigidMesh->vertexOffset;
			inst.geom[3] = baseFlags | (rigidMesh->hasTangent ? kFlagHasTangent : 0u) | plantFlags;
			const UInt32 instIdx = (UInt32)sInstances.size();
			sInstances.push_back(inst);
			if (ObjectMotion::Live) {
				if (useGdwMotion) TrackMotionInGdwRigid(g, xf, inst, instIdx);
				else if (NoteRigidMotionOf) NoteRigidMotionOf(g);
			}
		} else {
			inst.row0[0] = 1.0f; inst.row1[1] = 1.0f; inst.row2[2] = 1.0f;
			const UInt32 instBase = (UInt32)sInstances.size();
			UInt16 partBoneBases[16] = {};
			UInt16 partBoneCounts[16] = {};
			for (UInt32 i = 0; i < skinPrep.partCount; i++) {
				const NiSkinPartition::Partition* part = skinPrep.parts[i];
				const CachedMesh* pm = skinPrep.meshes[i];
				const UInt32 boneOffset = (UInt32)(sBones.size() / 12u);
				partBoneBases[i]  = (UInt16)boneOffset;
				partBoneCounts[i] = (UInt16)part->Bones;
				const size_t base = sBones.size();
				sBones.resize(base + (size_t)part->Bones * 12u);
				for (UInt32 b = 0; b < part->Bones; b++) {
					memcpy(&sBones[base + (size_t)b * 12u], &sTmpSkinBones[(size_t)part->pBones[b] * 12u], 12u * sizeof(float));
				}
				inst.bmin[0] = skinPrep.bmin[i][0]; inst.bmin[1] = skinPrep.bmin[i][1]; inst.bmin[2] = skinPrep.bmin[i][2];
				inst.bmax[0] = skinPrep.bmax[i][0]; inst.bmax[1] = skinPrep.bmax[i][1]; inst.bmax[2] = skinPrep.bmax[i][2];
				inst.geom[0] = pm->firstIndex;
				inst.geom[1] = pm->indexCount;
				inst.geom[2] = pm->vertexOffset;
				inst.geom[3] = baseFlags | (pm->hasTangent ? kFlagHasTangent : 0u) | kFlagSkinned | ((boneOffset & 0x3FFFu) << 17u);
				sInstances.push_back(inst);
			}
			if (ObjectMotion::Live) {
				if (useGdwMotion) TrackMotionInGdwSkinned(g, skinPrep.partCount, instBase, partBoneBases, partBoneCounts);
				else if (NoteSkinnedMotionOf) NoteSkinnedMotionOf(g, sTmpSkinBones.data(), skin->Bones);
			}
			sSkinnedClaimed++;
			sSkinnedParts += skinPrep.partCount;
		}

		const bool skipSkinSpec = isSkinShader && TheShaderManager && TheShaderManager->Shaders.Skin && TheShaderManager->Shaders.Skin->MuteGameHighlights;
		const bool isParallaxShader = (shaderVt == kVtblParallaxShader);
		sClaimedPasses.Insert(pass);
		ClaimCompanionPasses(g, pp, hasRmaos || useEnvMap || wantsLegacyEnv, isSkinShader, skipSkinSpec, isParallaxShader);
		if (isSkinShader) {
			sClaimedSkinGeom.Insert(g);
			DeferredSkin::DrawnThisSpan = true;
		}
		if (isParallaxShader && DeferredRenderer::Live) {
			sClaimedParallaxGeom.Insert(g);
		}
		if (passId >= 0xD7u && passId <= 0xFAu) sClaimedAdGeom.Insert(g);
		if (passId >= 0x17Fu && passId <= 0x1BAu) sClaimedL30Geom.Insert(g);
		sClaimedCount++;
		if (hasSun) sHasSunClaimed = true;
		if (outerCovered) OuterRingLod::NotifyNearRefDrawn(outerRefFid);
		return true;
	}

	void BuildCameraRelVP(const NiCamera* cam, const D3DXMATRIX& proj, D3DXMATRIX& out) {
		const NiMatrix33& axes = cam->m_worldTransform.rot;
		D3DXMATRIX view;
		D3DXMatrixIdentity(&view);
		// View columns: side, up, fwd (matching RenderManager::SetupSceneCamera, zero translation -> camera-relative input)
		for (int r = 0; r < 3; r++) {
			view.m[r][0] = axes.data[r][2]; // side
			view.m[r][1] = axes.data[r][1]; // up
			view.m[r][2] = axes.data[r][0]; // fwd
		}
		D3DXMatrixMultiply(&out, &view, &proj);
	}

	void NormalizePlane(const float in[4], float out[4]) {
		const float len = sqrtf(in[0] * in[0] + in[1] * in[1] + in[2] * in[2]);
		const float inv = len > 1e-8f ? 1.0f / len : 0.0f;
		out[0] = in[0] * inv; out[1] = in[1] * inv; out[2] = in[2] * inv; out[3] = in[3] * inv;
	}

	void ComputePyramid(UINT rectW, UINT rectH, Occlusion::MipLayout out[kHizLevels], UINT& totalElems) {
		UINT w = (std::max)(1u, (rectW + 7u) / 8u);
		UINT h = (std::max)(1u, (rectH + 7u) / 8u);
		UINT off = 0u;
		for (UINT k = 0; k < kHizLevels; k++) {
			out[k] = { off, w, h };
			off += w * h;
			w = (std::max)(1u, (w + 1u) / 2u);
			h = (std::max)(1u, (h + 1u) / 2u);
		}
		totalElems = off;
	}

	void FormatFallbackReasons(const unsigned reasons[FbReasonCount], char* buf, size_t bufSize) {
		if (!buf || !bufSize) return;
		buf[0] = '\0';
		size_t pos = 0;
		for (unsigned i = 0; i < FbReasonCount && pos + 1 < bufSize; i++) {
			if (reasons[i]) {
				const int n = snprintf(buf + pos, bufSize - pos, "%s%s=%u", pos ? " " : "", FallbackReasonNames[i], reasons[i]);
				if (n <= 0) break;
				pos += (size_t)n;
				if (pos >= bufSize) { pos = bufSize - 1; break; }
			}
		}
	}

	void FormatFlagBits(const unsigned fl0Bits[32], const unsigned fl1Bits[32], char* buf, size_t bufSize) {
		if (!buf || !bufSize) return;
		buf[0] = '\0';
		size_t pos = 0;
		auto appendFmt = [&](const char* fmt, auto... args) -> bool {
			if (pos + 1 >= bufSize) return false;
			const int n = snprintf(buf + pos, bufSize - pos, fmt, args...);
			if (n <= 0) return false;
			pos += (size_t)n;
			if (pos >= bufSize) { pos = bufSize - 1; return false; }
			return true;
		};
		auto appendGroup = [&](const char* name, const unsigned bits[32]) {
			bool any = false;
			for (int b = 0; b < 32; b++) if (bits[b]) { any = true; break; }
			if (!any || pos + 16 >= bufSize) return;
			if (!appendFmt(" %s[", name)) return;
			bool first = true;
			for (int b = 0; b < 32 && pos + 16 < bufSize; b++) {
				if (bits[b]) {
					if (!appendFmt("%s0x%X=%u", first ? "" : " ", 1u << b, bits[b])) break;
					first = false;
				}
			}
			appendFmt("]");
		};
		appendGroup("fl0", fl0Bits);
		appendGroup("fl1", fl1Bits);
	}

	void PollReadback() {
		if (!sReadback) return;
		const int oldest = (int)((sFrameCounter + 1u) & 3u);
		if (!sRbPending[oldest] || !sStatsRb[oldest]) return;

		UInt32 counts[kStatsBytes / 4] = {};
		if (sReadback->TryReadback(sStatsRb[oldest], 0, kStatsBytes, counts) == S_OK) {
			sRbPending[oldest] = false;
			Stats.pass1Back     = counts[0] + counts[8];
			Stats.pass1TwoSided = counts[1] + counts[9];
			Stats.pass2Back     = counts[3] + counts[10];
			Stats.pass2TwoSided = counts[4] + counts[11];
			Stats.frustumCulled = counts[5];
			Stats.hizOccluded   = counts[6];
		}
	}

	bool UploadGrassFrameAndBatches(bool forceFrameUpload = false, UINT vpW = 0u, UINT vpH = 0u, const Occlusion::MipLayout* curHizLvl = nullptr, bool hizValid = false, UINT vpX = 0u, UINT vpY = 0u, bool terrainSnapValid = false) {
		if (!sGrassActive || sGrassBatches.empty() || !sGrassReady) return false;
		if (!forceFrameUpload && sGrassUploadedThisFrame) return true;
		if (!TheRenderManager || !TheShaderManager || !TheShaderManager->Shaders.Grass || !WorldSceneGraph || !WorldSceneGraph->camera)
			return false;

		ID3D9NvrExt* ext = DxvkCompute::Extension();
		if (!ext) return false;

		const UINT batchCount = (UINT)sGrassBatches.size();
		const bool reversed = TheRenderManager->IsReversedDepth();
		NiCamera* cam = WorldSceneGraph->camera;
		const GrassShaders* grass = TheShaderManager->Shaders.Grass;
		const PBRShaders* pbr = TheShaderManager->Shaders.PBR;
		const SkyShaders* sky = TheShaderManager->Shaders.Sky;
		const SandstormEffect* sandstorm = TheShaderManager->Effects.Sandstorm;

		D3DXMATRIX camRelVP;
		BuildCameraRelVP(cam, NiDX9Renderer::GetSingleton()->projMatrix, camRelVP);

		GpuGrassFrame frame = {};
		for (int c = 0; c < 4; c++) {
			frame.vpRows[c][0] = camRelVP.m[0][c];
			frame.vpRows[c][1] = camRelVP.m[1][c];
			frame.vpRows[c][2] = camRelVP.m[2][c];
			frame.vpRows[c][3] = camRelVP.m[3][c];
		}

		const float pL[4]  = { frame.vpRows[3][0] + frame.vpRows[0][0], frame.vpRows[3][1] + frame.vpRows[0][1], frame.vpRows[3][2] + frame.vpRows[0][2], frame.vpRows[3][3] + frame.vpRows[0][3] };
		const float pR[4]  = { frame.vpRows[3][0] - frame.vpRows[0][0], frame.vpRows[3][1] - frame.vpRows[0][1], frame.vpRows[3][2] - frame.vpRows[0][2], frame.vpRows[3][3] - frame.vpRows[0][3] };
		const float pB[4]  = { frame.vpRows[3][0] + frame.vpRows[1][0], frame.vpRows[3][1] + frame.vpRows[1][1], frame.vpRows[3][2] + frame.vpRows[1][2], frame.vpRows[3][3] + frame.vpRows[1][3] };
		const float pT[4]  = { frame.vpRows[3][0] - frame.vpRows[1][0], frame.vpRows[3][1] - frame.vpRows[1][1], frame.vpRows[3][2] - frame.vpRows[1][2], frame.vpRows[3][3] - frame.vpRows[1][3] };
		const float pZ0[4] = { frame.vpRows[2][0], frame.vpRows[2][1], frame.vpRows[2][2], frame.vpRows[2][3] };
		const float pZ1[4] = { frame.vpRows[3][0] - frame.vpRows[2][0], frame.vpRows[3][1] - frame.vpRows[2][1], frame.vpRows[3][2] - frame.vpRows[2][2], frame.vpRows[3][3] - frame.vpRows[2][3] };
		NormalizePlane(pL, frame.frustumPlanes[0]);
		NormalizePlane(pR, frame.frustumPlanes[1]);
		NormalizePlane(pB, frame.frustumPlanes[2]);
		NormalizePlane(pT, frame.frustumPlanes[3]);
		NormalizePlane(reversed ? pZ1 : pZ0, frame.frustumPlanes[4]);
		NormalizePlane(reversed ? pZ0 : pZ1, frame.frustumPlanes[5]);

		frame.camPos[0] = (float)sCamOrigin[0];
		frame.camPos[1] = (float)sCamOrigin[1];
		frame.camPos[2] = (float)sCamOrigin[2];
		frame.camPos[3] = (float)batchCount;

		const float* c4 = (const float*)0x01200550;
		frame.windData[0] = c4[0]; frame.windData[1] = c4[1]; frame.windData[2] = c4[2]; frame.windData[3] = c4[3];
		if (GrassWind::On) {
			frame.windLanes[0] = GrassWind::Lanes[0];
			frame.windLanes[1] = GrassWind::Lanes[1];
			frame.windLanes[2] = GrassWind::Lanes[2];
			frame.windLanes[3] = GrassWind::Lanes[3];
		}
		frame.grassPairing[0] = 1.0f;
		frame.grassPairing[1] = sandstorm ? sandstorm->GrassStorm[0] : 0.0f;
		frame.grassPairing[2] = GrassWind::On ? GrassWind::ClockNow : (sandstorm ? sandstorm->GrassStorm[1] : 0.0f);
		frame.grassPairing[3] = 0.0f;

		frame.alphaParam[0] = 0.4f;
		frame.alphaParam[1] = 0.0f;
		float grassFadeStart = (sIniGrassStart && sIniGrassStart->fValue > 0.0f) ? sIniGrassStart->fValue : sGrassFadeStart;
		float grassFadeRange = (std::max)((sIniGrassRange && sIniGrassRange->fValue > 0.0f) ? sIniGrassRange->fValue : sGrassFadeRange, 1.0f);
		// When outer-ring grass cells are loaded & active, bridge inner grass fade smoothly into the outer-grass
		// fade-in band inside the 5x5 cell border so inner grass fades out as outer grass fades in.
		if (OuterRingLod::IsGrassActive()) {
			float outerGrassFade[4] = {};
			OuterRingLod::GetOuterGrassFade(grassFadeStart, grassFadeRange, outerGrassFade);
			if (outerGrassFade[3] > 0.0f && outerGrassFade[1] > outerGrassFade[0]) {
				const float bridgeStart = outerGrassFade[0] + 300.0f;
				const float bridgeRange = (std::max)(outerGrassFade[1] - bridgeStart + 400.0f, 1200.0f);
				if (grassFadeStart > bridgeStart) {
					grassFadeStart = bridgeStart;
					grassFadeRange = (std::min)(grassFadeRange, bridgeRange);
				}
			}
		}
		frame.alphaParam[2] = grassFadeStart;
		frame.alphaParam[3] = grassFadeRange;

		frame.bendData[0] = grass->Constants.Bend.x;
		frame.bendData[1] = grass->Constants.Bend.y;
		frame.bendData[2] = grass->Constants.Bend.z;
		frame.bendData[3] = grass->Constants.Bend.w;

		frame.translucency[0] = pbr ? pbr->Constants.Translucency.x : 0.0f;
		frame.translucency[1] = pbr ? (std::max)(pbr->Constants.Translucency.y, 1.0e-4f) : 1.0f;
		frame.translucency[2] = pbr ? pbr->Constants.Translucency.z : 0.0f;
		frame.translucency[3] = grass->BendPush;

		const D3DXVECTOR4& sd = TheShaderManager->ShaderConst.SunDir;
		const float sLen = sqrtf(sd.x * sd.x + sd.y * sd.y + sd.z * sd.z);
		if (sLen > 1.0e-6f) {
			frame.sunDir[0] = sd.x / sLen;
			frame.sunDir[1] = sd.y / sLen;
			frame.sunDir[2] = sd.z / sLen;
		} else {
			frame.sunDir[0] = 0.0f;
			frame.sunDir[1] = 0.0f;
			frame.sunDir[2] = 1.0f;
		}
		frame.sunDir[3] = sGrassAddlX;

		const D3DXVECTOR4& sunCol = TheShaderManager->ShaderConst.sunColor;
		frame.sunColor[0] = sunCol.x;
		frame.sunColor[1] = sunCol.y;
		frame.sunColor[2] = sunCol.z;
		frame.sunColor[3] = (grass->Constants.Scale.w >= 2.0f) ? 1.0f : 0.0f;

		const float gamma = (std::max)(LinearScene::Gamma, 1.0f);
		const float invGamma = 1.0f / gamma;
		const D3DXVECTOR4& sunAmb = TheShaderManager->ShaderConst.sunAmbient;
		frame.ambientColor[0] = sunAmb.x;
		frame.ambientColor[1] = sunAmb.y;
		frame.ambientColor[2] = sunAmb.z;
		frame.ambientColor[3] = gamma;

		float fogCols[4] = {};
		const bool fogOn = DeferredFog::Params(fogCols);
		const D3DXVECTOR4& fogDist = TheShaderManager->ShaderConst.fogData;
		frame.fogColor[0]  = fogCols[0]; frame.fogColor[1] = fogCols[1]; frame.fogColor[2] = fogCols[2];
		frame.fogColor[3]  = fogOn ? 1.0f : 0.0f;
		frame.fogParams[0] = fogDist.x;
		frame.fogParams[1] = 1.0f / (std::max)(fogDist.y - fogDist.x, 1.0e-3f);
		frame.fogParams[2] = (std::max)(fogDist.w, 1.0e-4f);
		frame.fogParams[3] = invGamma;

		frame.brightness[0] = grass->Constants.Brightness.x;
		frame.brightness[1] = grass->Constants.Brightness.y;
		frame.brightness[2] = grass->Constants.Brightness.z;
		frame.brightness[3] = grass->Constants.Brightness.w;

		frame.pbrMisc[0] = LinearScene::Linear ? 1.0f : 0.0f;
		frame.pbrMisc[1] = (pbr && pbr->Constants.Data.z > 0.0f) ? pbr->Constants.Data.z : 1.0f;
		frame.pbrMisc[2] = (pbr && pbr->Constants.Data.w > 0.0f) ? pbr->Constants.Data.w : 1.0f;
		frame.pbrMisc[3] = pbr ? pbr->Constants.LinearScales.z : 0.0f;

		frame.materialParams[0] = grass->NormalMaps.Enabled ? grass->NormalMaps.Strength : 0.0f;
		frame.materialParams[1] = grass->Specular.Enabled ? grass->Specular.Strength : 0.0f;
		frame.materialParams[2] = grass->Specular.Glossiness;
		frame.materialParams[3] = grass->Interaction.Debug ? 1.0f : 0.0f;

		frame.extraParams[0] = pbr ? pbr->Constants.Linear.z : 1.0f;
		const TAAEffect* taa = TheShaderManager ? TheShaderManager->Effects.TAA : nullptr;
		frame.extraParams[1] = taa ? (std::clamp)(taa->WorldMipBias(), -3.0f, 0.0f) : 0.0f;
		frame.extraParams[2] = AlphaHash::Live ? 1.0f : 0.0f;
		// Keep distance-fade IGN screen-locked (0.0) so fading grass never shimmers at 60 Hz under TAA/DLSS jitter
		frame.extraParams[3] = 0.0f;
		frame.alphaHash[0] = AlphaHash::Constant.x;
		frame.alphaHash[1] = AlphaHash::Constant.y;
		frame.alphaHash[2] = AlphaHash::Constant.z;
		frame.alphaHash[3] = AlphaHash::Constant.w;

		if (sky) {
			// Use Terrain sky irradiance SH so grass matches hillside ambient instead of brighter object SH
			const D3DXVECTOR4& t0 = sky->Constants.IrradianceTerrain[0];
			const bool hasTerrainSh = (fabsf(t0.x) + fabsf(t0.y) + fabsf(t0.z)) > 1.0e-6f;
			const D3DXVECTOR4* shSrc = hasTerrainSh ? sky->Constants.IrradianceTerrain : sky->Constants.IrradianceObjects;
			for (int i = 0; i < 9; i++) {
				frame.skySH[i][0] = shSrc[i].x;
				frame.skySH[i][1] = shSrc[i].y;
				frame.skySH[i][2] = shSrc[i].z;
				frame.skySH[i][3] = shSrc[i].w;
			}
		}

		const int lampCount = (int)(std::min)(grass->Constants.LightData.x, 8.0f);
		auto linChan = [&](float v) -> float {
			return (gamma > 1.0f) ? powf((std::max)(v, 0.0f), gamma) : v;
		};
		const float lightScale = frame.pbrMisc[1];
		const float ambScale   = frame.pbrMisc[2];
		frame.linSunBase[0] = linChan(sunCol.x * lightScale);
		frame.linSunBase[1] = linChan(sunCol.y * lightScale);
		frame.linSunBase[2] = linChan(sunCol.z * lightScale);
		const float sunLumBase = 0.2126f * frame.linSunBase[0] + 0.7152f * frame.linSunBase[1] + 0.0722f * frame.linSunBase[2];
		frame.linSunBase[3] = sunLumBase;
		if (sunLumBase > 1.0e-8f) {
			frame.fdHue[0] = frame.linSunBase[0] / sunLumBase;
			frame.fdHue[1] = frame.linSunBase[1] / sunLumBase;
			frame.fdHue[2] = frame.linSunBase[2] / sunLumBase;
			const float bbHi = frame.fdHue[0] * frame.fdHue[0] + frame.fdHue[1] * frame.fdHue[1] + frame.fdHue[2] * frame.fdHue[2];
			frame.fdHue[3] = (bbHi > 1.0e-12f) ? (1.0f / bbHi) : 0.0f;
		}
		frame.linAmbBase[0] = linChan(sunAmb.x * ambScale);
		frame.linAmbBase[1] = linChan(sunAmb.y * ambScale);
		frame.linAmbBase[2] = linChan(sunAmb.z * ambScale);
		frame.linAmbBase[3] = exp2f(frame.extraParams[1]);

		frame.lightData[0] = grass->Constants.LightData.x;
		frame.lightData[1] = grass->Constants.LightData.y;
		frame.lightData[2] = grass->Constants.LightData.z;
		frame.lightData[3] = (float)DebugMode;
		for (int i = 0; i < lampCount; i++) {
			frame.lampPos[i][0]   = grass->LightPosition[i].x;
			frame.lampPos[i][1]   = grass->LightPosition[i].y;
			frame.lampPos[i][2]   = grass->LightPosition[i].z;
			frame.lampPos[i][3]   = grass->LightPosition[i].w;
			frame.lampColor[i][0] = linChan(grass->LightColor[i].x * lightScale);
			frame.lampColor[i][1] = linChan(grass->LightColor[i].y * lightScale);
			frame.lampColor[i][2] = linChan(grass->LightColor[i].z * lightScale);
			frame.lampColor[i][3] = grass->LightColor[i].w;
		}

		frame.hizFwd[3] = cam->Frustum.Near;
		frame.hizDim[2] = (float)vpW;
		frame.hizDim[3] = (float)vpH;
		if (hizValid && curHizLvl) {
			frame.hizOrigin[3] = 1.0f;
			frame.hizDim[0]    = (float)curHizLvl[0].w;
			frame.hizDim[1]    = (float)curHizLvl[0].h;
			for (UINT k = 0; k < kHizLevels; k++) {
				frame.curHizLvl[k][0] = curHizLvl[k].off;
				frame.curHizLvl[k][1] = curHizLvl[k].w;
				frame.curHizLvl[k][2] = curHizLvl[k].h;
			}
		}

		double visTriSum = 0.0;
		for (const GpuGrassBatch& b : sGrassBatches)
			visTriSum += (double)b.texAndTufts[3] * (double)(b.geom[1] / 3u);
		// Compute 360-degree camera-rotation-invariant scene tuft count and complexity across all loaded patches
		// within visible fade range (not frustum-culled sGrassBatches) so turning the camera never waves thinning/LOD.
		UInt32 sceneTufts = 0u;
		double sceneTriSum = 0.0;
		const float maxSceneFade = (frame.alphaParam[2] > 100.0f) ? (frame.alphaParam[2] + frame.alphaParam[3] + 128.0f) : 0.0f;
		for (const auto& kv : sGrassPatchCache) {
			const CachedGrassPatch& p = kv.second;
			if (p.tuftCount == 0u) continue;
			if (maxSceneFade > 0.0f) {
				const float dx = p.center[0] - (float)sCamOrigin[0];
				const float dy = p.center[1] - (float)sCamOrigin[1];
				const float dz = p.center[2] - (float)sCamOrigin[2];
				const float lim = maxSceneFade + p.patchRadius;
				if (dx * dx + dy * dy + dz * dz > lim * lim) continue;
			}
			sceneTufts  += p.tuftCount;
			sceneTriSum += (double)p.tuftCount * (double)(p.indexCount / 3u);
		}
		if (sceneTufts < sGrassTufts) {
			sceneTufts  = sGrassTufts;
			sceneTriSum = visTriSum;
		}
		const float curTufts   = (float)sceneTufts;
		const float curAvgTris = (sceneTufts > 0u) ? (float)(sceneTriSum / (double)sceneTufts) : 0.0f;
		const UInt64 emaNowMs = GetTickCount64();
		if (sSmoothedGrassTufts <= 0.0f) {
			sSmoothedGrassTufts   = curTufts;
			sSmoothedGrassAvgTris = curAvgTris;
			sLastGrassEmaMs       = emaNowMs;
		} else if (forceFrameUpload) {
			// Frame-rate-independent time-based EMA (~0.4s time constant) across cell-boundary crossings
			const float dtSec = (sLastGrassEmaMs > 0ull && emaNowMs > sLastGrassEmaMs)
				? std::clamp((float)(emaNowMs - sLastGrassEmaMs) * 0.001f, 0.001f, 0.10f)
				: 0.016f;
			sLastGrassEmaMs = emaNowMs;
			const float emaAlpha = 1.0f - expf(-dtSec * 2.5f);
			sSmoothedGrassTufts   += (curTufts   - sSmoothedGrassTufts)   * emaAlpha;
			sSmoothedGrassAvgTris += (curAvgTris - sSmoothedGrassAvgTris) * emaAlpha;
		}
		const GrassCardLod::ThinLodParams tp = GrassCardLod::ComputeThinLodParams(
			frame.alphaParam[2], frame.alphaParam[3],
			(uint32_t)lrintf((std::max)(sSmoothedGrassTufts, 0.0f)), sSmoothedGrassAvgTris);
		sLastGrassThinLod = tp;
		frame.thinLodParams[0]  = tp.thinStart;
		frame.thinLodParams[1]  = tp.thinStrength;
		frame.thinLodParams[2]  = tp.lod1Dist;
		frame.thinLodParams[3]  = tp.lod2Dist;
		const WetnessEffectsShaders* wetFx = TheShaderManager->Shaders.Wetness;
		const bool wetActive = wetFx && wetFx->Enabled && TheShaderManager->GameState.isExterior;
		const float grassWet = wetActive ? (std::clamp)((std::max)(wetFx->Wetness, wetFx->PuddleWetness * 0.65f), 0.0f, 1.0f) : 0.0f;
		frame.thinRingParams[0] = tp.nearEnd;
		frame.thinRingParams[1] = tp.thinEnd;
		frame.thinRingParams[2] = grassWet;
		frame.thinRingParams[3] = terrainSnapValid ? 1.0f : 0.0f;

		frame.limits[0] = kGrassRingCount * 2u * kMaxGrassVisPerBucket;
		frame.limits[1] = batchCount;
		frame.limits[2] = reversed ? 1u : 0u;
		frame.limits[3] = (vpX & 0xFFFFu) | ((vpY & 0xFFFFu) << 16u);

		if (!UploadBufferChunked(ext, sGrassFrameBuf, 0, &frame, (UINT)sizeof(frame))) {
			return false;
		}
		if (!sGrassUploadedThisFrame) {
			const bool sameBatches = (sGrassBufEpoch == sBindlessTexEpoch) &&
				(sLastUploadedGrassBatches.size() == sGrassBatches.size()) &&
				(std::memcmp(sLastUploadedGrassBatches.data(), sGrassBatches.data(), (size_t)batchCount * sizeof(GpuGrassBatch)) == 0);
			const bool sameChunks = (sGrassBufEpoch == sBindlessTexEpoch) &&
				(sLastUploadedGrassChunks.size() == sGrassChunks.size()) &&
				(sGrassChunks.empty() || std::memcmp(sLastUploadedGrassChunks.data(), sGrassChunks.data(), sGrassChunks.size() * sizeof(UInt32)) == 0);
			if (sameBatches && sameChunks) {
				sGrassUploadSkips++;
			} else {
				if (!sameBatches) {
					if (!UploadBufferChunked(ext, sGrassBatchBuf, 0, sGrassBatches.data(), batchCount * (UINT)sizeof(GpuGrassBatch)))
						return false;
					sLastUploadedGrassBatches = sGrassBatches;
				}
				if (!sameChunks && !sGrassChunks.empty()) {
					if (!UploadBufferChunked(ext, sGrassChunkBuf, 0, sGrassChunks.data(), (UINT)(sGrassChunks.size() * sizeof(UInt32))))
						return false;
					sLastUploadedGrassChunks = sGrassChunks;
				}
				sGrassBufEpoch = sBindlessTexEpoch;
			}
		}
		sGrassUploadedThisFrame = true;
		return true;
	}

	void SyncCellAndPools() {
		TESObjectCELL* cell = Player ? Player->parentCell : nullptr;
		if (!cell) return;
		if (cell != sLastCell) {
			if (sLastCellStats.claimed > 0u || sLastCellStats.fallbackPasses > 0u) {
				char fbBuf[256], flBuf[256];
				FormatFallbackReasons(sLastCellStats.fallbackReasons, fbBuf, sizeof(fbBuf));
				FormatFlagBits(sLastCellStats.skipFl0Bits, sLastCellStats.skipFl1Bits, flBuf, sizeof(flBuf));
				Logger::Log("GPU DRIVEN WORLD (cell): claimed=%u skinned=%u(%u) ring0=%uc/%ur(%uw)/%ug(skip=%u) grass=%u(t=%u fb=%u) leaves=%u(fb=%u) meshes=%u texSlots=%u texReg=%u hit=%u begin=%.2fms fallback=%u [%s]%s",
					sLastCellStats.claimed, sLastCellStats.skinnedClaimed, sLastCellStats.skinnedParts,
					sLastCellStats.ring0Cells, sLastCellStats.ring0Refs, sLastCellStats.ring0WholeRefs, sLastCellStats.ring0Geoms, sLastCellStats.ring0AccumSkipped,
					sLastCellStats.grassClaimed, sLastCellStats.grassTufts, sLastCellStats.grassFallback,
					sLastCellStats.leafClaimed, sLastCellStats.leafFallback,
					sLastCellStats.cachedMeshes, sLastCellStats.textureSlots,
					sLastCellStats.texRegCalls, sLastCellStats.texCacheHits, sLastCellStats.beginMs,
					sLastCellStats.fallbackPasses, fbBuf, flBuf);
			}
			sGeoClaimCache.clear();
			sSteadyTexSlots.clear();
			const bool wsChanged = sLastCell &&
				(cell->worldSpace != sLastWorldSpace || cell->IsInterior() != sLastInterior);
			if (wsChanged || (sTextureSlots > 6000u && !(sRing0TickedThisFrame && sRing0AccumSkipped > 0u))) {
				Ring0World::InvalidateAll();
				sRing0Active = false;
				sRing0TickedThisFrame = false;
				sRing0AccumSkipped = 0u;
				if (wsChanged) {
					OuterRingLod::OnWorldSpaceChanging(cell->worldSpace);
					TextureOffload::OnWorldSpaceChanged();
					AssetBank::NotifyWorldSpaceChanged();
				}
				ResetPools(wsChanged);
			} else if (sGrassTuftAlloc.used > (kMaxGrassTufts * 85u) / 100u) {
				ResetGrassTuftPool();
			}
			sLastCell = cell;
			sLastWorldSpace = cell->worldSpace;
			sLastInterior = cell->IsInterior();
		}
	}

} // namespace

void OnFrameStart() {
	sRing0TickedThisFrame = false;
	sRing0AccumSkipped = 0u;
	RefreshSettings();
	if (sWanted && sReady) SyncCellAndPools();
}

bool BeginRing0Accumulate(NiCamera* camera) {
	RefreshSettings();
	sRing0TickedThisFrame = false;
	sRing0AccumSkipped = 0u;
	sRing0Active = false;
	if (!sWanted || !sReady || !sRing0Ready || !sRing0Wanted || !sRing0BypassWanted) return false;
	if (!camera || !WorldSceneGraph || camera != WorldSceneGraph->camera) return false;
	if (!TheShaderManager || !TheShaderManager->GameState.isExterior) return false;
	if (!DeferredRenderer::Live || !DeferredRenderer::GBufferV2() || !DeferredRenderer::SunRuns()) return false;
	if (OnePassDepth::Mode != 0 || IsMaterialDebugViewActive() || RtPathTrace::Replacing() || !CapturedNormals::Live) return false;
	if (sTextureSlots > 5800u || sBindlessHitFull) return false;
	if (sLastCell && Player && Player->parentCell && Player->parentCell != sLastCell &&
		(Player->parentCell->worldSpace != sLastWorldSpace || Player->parentCell->IsInterior() != sLastInterior))
		return false;
	ID3D9NvrExt* r0Ext = DxvkCompute::Extension();
	if (!r0Ext || !sRing0InstBuf) return false;

	sObjDisplaceLive = DxvkCompute::DisplaceObjectsActive();
	RefreshHdrEmitScale();
	sFrameTexCache.Clear();
	sFrameRawTexCache.Clear();
	const NiPoint3& camPos = camera->m_worldTransform.pos;
	sCamOrigin[0] = camPos.x;
	sCamOrigin[1] = camPos.y;
	sCamOrigin[2] = camPos.z;

	auto flushSlot = [&](uint32_t slotIdx, const Ring0World::RawInstance& raw) -> bool {
		return sRing0InstBuf && SUCCEEDED(r0Ext->UpdateBuffer(sRing0InstBuf, slotIdx * (UINT)sizeof(GpuWorldInstance), (UINT)sizeof(GpuWorldInstance), raw.data));
	};
	auto flushAll = [&](const Ring0World::RawInstance* src, uint32_t cnt) -> bool {
		return sRing0InstBuf && UploadBufferChunked(r0Ext, sRing0InstBuf, 0u, src, cnt * (UINT)sizeof(GpuWorldInstance));
	};
	{
		HookTimer::Scope _htR0(HookTimer::kGdwRing0Tick);
		sRing0Active = Ring0World::TickFrame(true, true, sCamOrigin, BuildRing0Geom, flushSlot, flushAll);
	}
	sRing0TickedThisFrame = true;
	return sRing0Active && (Ring0World::WholeNodeCount() > 0u);
}

bool ShouldBypassAccumulateFadeNode(void* fadeNode) {
	if (!sRing0Active || !sRing0TickedThisFrame || !sRing0BypassWanted || !fadeNode) return false;
	uint32_t refFid = 0u;
	if (!Ring0World::TryBypassFadeNode(fadeNode, refFid)) return false;
	if (refFid && OuterRingLod::IsRefCoveredByOuter(refFid))
		OuterRingLod::NotifyNearRefDrawn(refFid);
	sRing0AccumSkipped++;
	return true;
}

void BeginFrame(IDirect3DDevice9* dev, void* accumulator, UInt32 first, UInt32 last, SInt32 group, bool world) {
	RefreshActorPerfBridge();
	Active = false;
	sInstances.clear();
	if (sInstances.capacity() < 2048u) sInstances.reserve(2048u);
	sInnerMatDescs.clear();
	ResetInnerMatTable();
	sHasCoatedInsts = false;
	sBones.clear();
	sWorldDrawnThisFrame = false;
	sMotionEntries.clear();
	sMotionCmdsBack.clear();
	sMotionCmdsTwo.clear();
	sMotionDrawnCount = 0u;
	if (sBoneBufs[0] && sBoneBufs[1]) {
		const UInt32 curFrame = TheFrameRateManager ? TheFrameRateManager->FrameNumber : 0u;
		sBoneRing = (sMotionPrevValid && sMotionPrevFrame == curFrame - 1u) ? (sMotionPrevBoneSlot ^ 1u) : 0u;
		sBoneBuf = sBoneBufs[sBoneRing];
		sPrevBoneBuf = sBoneBufs[sBoneRing ^ 1u];
		if (ObjectMotion::Live && (curFrame - sMotionHist.lastPruneFrame) >= 120u)
			sMotionHist.Prune(curFrame);
	}
	sClaimedPasses.Clear();
	sClaimedAdGeom.Clear();
	sClaimedL30Geom.Clear();
	sClaimedSkinGeom.Clear();
	sClaimedParallaxGeom.Clear();
	sClaimedBlendPasses.Clear();
	sBlendActive = false;
	sBlendFrameValid = false;
	sBlendClaimed = 0u;
	sFrameTexCache.Clear();
	sFrameRawTexCache.Clear();
	sClaimedCount = 0;
	sHasSunClaimed = false;
	sSkinnedClaimed = 0;
	sSkinnedParts = 0;
	sFallbackCount = 0;
	std::memset(sFallbackReasons, 0, sizeof(sFallbackReasons));
	std::memset(sSkipMatSub, 0, sizeof(sSkipMatSub));
	std::memset(sSkipFl0Bits, 0, sizeof(sSkipFl0Bits));
	std::memset(sSkipFl1Bits, 0, sizeof(sSkipFl1Bits));
	sUnclaimedN = 0u;
	sLeafClaimed = 0u;
	sLeafFallback = 0u;
	sLeafActive = false;
	sCompanionFogClaimed = 0u;
	sCompanionEnvClaimed = 0u;
	sNoLightClaimed = 0u;
	sLandFadeSkipped = 0u;
	sRing0Claimed = 0u;
	if (!sRing0TickedThisFrame) {
		sRing0Active = false;
		sRing0AccumSkipped = 0u;
	}
	sLeafInstances.clear();
	sLeafIndirectCmds.clear();
	sClaimedLeafPasses.Clear();
	sObjDisplaceLive = DxvkCompute::DisplaceObjectsActive();
	sTexRegCalls = 0;
	sTexCacheHits = 0;

	if (world && first == 1u && last == 0x25Bu && group < 0) {
		sGrassActive = false;
		sGrassAllClaimed = false;
		sGrassUploadedThisFrame = false;
		sGrassBatches.clear();
		sGrassBatchLods.clear();
		sGrassBatchDistSq.clear();
		sGrassInitCmds.clear();
		sGrassShadowInitCmds.clear();
		sGrassShadowNearInitCmds.clear();
		sGrassBackBatches = 0;
		sGrassTwoBatches = 0;
		sGrassMaxBatchTufts = 0;
		sGrassClaimed = 0;
		sGrassTufts = 0;
		sGrassFallback = 0;
		sGrassMs = 0.0f;
		sClaimedGrassPasses.Clear();
		Stats.grassClaimed = 0;
		Stats.grassTufts = 0;
		Stats.grassFallback = 0;
		Stats.grassMs = 0.0f;
	}

	RefreshSettings();
	sListReady = false;
	TwoPass = sTwoPass;
	DebugMode = sDebugMode;
	Stats.active = false;
	Stats.skinnedClaimed = 0;
	Stats.skinnedParts = 0;
	std::memset(Stats.fallbackReasons, 0, sizeof(Stats.fallbackReasons));
	std::memset(Stats.skipFl0Bits, 0, sizeof(Stats.skipFl0Bits));
	std::memset(Stats.skipFl1Bits, 0, sizeof(Stats.skipFl1Bits));
	Stats.texRegCalls = 0;
	Stats.texCacheHits = 0;
	Stats.beginMs = 0.0f;
	Stats.renderMs = 0.0f;

	if (!sWanted || !world || first != 1u || last != 0x25Bu || group >= 0) return;
	if (!dev || !accumulator || !TheRenderManager || !TheShaderManager) return;
	if (!DeferredRenderer::Live || !DeferredRenderer::GBufferV2()) return;
	if (OnePassDepth::Mode != 0) return;
	if (!CapturedNormals::Live || !CapturedNormals::AlbedoDrawSurface() ||
		!CapturedNormals::MaterialDrawSurface() || !CapturedNormals::DrawSurface()) return;

	const bool isExterior = TheShaderManager->GameState.isExterior;
	if (isExterior && !DeferredRenderer::SunRuns()) return;
	if (!WorldSceneGraph || !WorldSceneGraph->camera) return;

	const UInt8* acc = (const UInt8*)accumulator;
	if (*(const UInt32*)(acc + 0x19C) != 0u || acc[0x164] || acc[0x165]) return;

	if (!EnsureInitialized()) return;
	sListReady = true;
	HookTimer::Scope _htBegin(HookTimer::kGdwBeginFrame);

	if (sQpcInvMs == 0.0) {
		LARGE_INTEGER freq;
		QueryPerformanceFrequency(&freq);
		sQpcInvMs = freq.QuadPart > 0 ? (1000.0 / (double)freq.QuadPart) : 0.0;
	}
	LARGE_INTEGER t0;
	QueryPerformanceCounter(&t0);

	// Log previous cell summary & reset mega-pools across worldspace/interior door transitions or >1024 textures / >85% buffers
	sInnerFrameSeq++;
	DrainRetiredInnerSpans();
	DrainRetiredBindlessSlots();
	bool needResetAfterEvict = false;
	{
		const UInt32 activeVerts = (sVertAlloc.used > sRetiredVerts) ? (sVertAlloc.used - sRetiredVerts) : 0u;
		const UInt32 activeIdx   = (sIdxAlloc.used > sRetiredIndices) ? (sIdxAlloc.used - sRetiredIndices) : 0u;
		const bool pressVerts = activeVerts > (kMaxVertices * 85u) / 100u || (sGeomPoolHitFull && (kMaxVertices - activeVerts) < kMaxVertices / 5u);
		const bool pressIdx   = activeIdx   > (kMaxIndices  * 85u) / 100u || (sGeomPoolHitFull && (kMaxIndices  - activeIdx)   < kMaxIndices  / 5u);
		if (pressVerts || pressIdx || sGeomPoolHitFull) {
			const UInt32 targetV = pressVerts ? (kMaxVertices / 5u) : 0u;
			const UInt32 targetI = pressIdx   ? (kMaxIndices  / 5u) : 0u;
			UInt32 evicted = EvictStaleInnerMeshes(120u, targetV, targetI);
			const UInt32 midVerts = (sVertAlloc.used > sRetiredVerts) ? (sVertAlloc.used - sRetiredVerts) : 0u;
			const UInt32 midIdx   = (sIdxAlloc.used > sRetiredIndices) ? (sIdxAlloc.used - sRetiredIndices) : 0u;
			const UInt32 remTargetV = ((kMaxVertices - midVerts) < kMaxVertices / 10u) ? (kMaxVertices / 5u) : 0u;
			const UInt32 remTargetI = ((kMaxIndices  - midIdx)   < kMaxIndices  / 10u) ? (kMaxIndices  / 5u) : 0u;
			if (remTargetV > 0u || remTargetI > 0u) {
				evicted += EvictStaleInnerMeshes(12u, remTargetV, remTargetI, true);
			}
			const UInt32 remVerts = (sVertAlloc.used > sRetiredVerts) ? (sVertAlloc.used - sRetiredVerts) : 0u;
			const UInt32 remIdx   = (sIdxAlloc.used > sRetiredIndices) ? (sIdxAlloc.used - sRetiredIndices) : 0u;
			if (sGeomPoolHitFull && (evicted == 0u || (kMaxVertices - remVerts) < kMaxVertices / 20u || (kMaxIndices - remIdx) < kMaxIndices / 20u)) {
				needResetAfterEvict = true;
			}
		}
	}

	// Log previous cell summary & recycle/reset mega-pools across transitions or bindless exhaustion
	if (sSteadyTexSlots.size() > 8192u) sSteadyTexSlots.clear();
	TESObjectCELL* cell = Player ? Player->parentCell : nullptr;
	const uint32_t curMatRev = MaterialRules::MaterialRevision();
	const UInt64 curDynKey = QueryDynamicStateKeyOf ? QueryDynamicStateKeyOf() : 0ull;
	if (sGeoClaimCacheRev != sSettingsRev || sGeoClaimCacheMatRev != curMatRev ||
	    sGeoClaimCacheDynKey != curDynKey || (cell && cell != sLastCell) || sGeoClaimCache.size() > 32768u) {
		sGeoClaimCache.clear();
		sSteadyTexSlots.clear();
		sGeoClaimCacheRev = sSettingsRev;
		sGeoClaimCacheMatRev = curMatRev;
		sGeoClaimCacheDynKey = curDynKey;
	}
	SyncCellAndPools();
	sFramesSinceReset++;
	if ((sTextureSlots > 7000u || sBindlessHitFull) && sFramesSinceReset >= 240u) {
		ResetPools();
	} else if (needResetAfterEvict && sFramesSinceReset >= 240u) {
		ResetGeometryPoolOnly();
	}
	if (sGrassTuftAlloc.used > (kMaxGrassTufts * 85u) / 100u) {
		ResetGrassTuftPool();
	}
	sGeomPoolHitFull = false;
	sBindlessHitFull = false;

	const NiPoint3& camPos = WorldSceneGraph->camera->m_worldTransform.pos;
	sCamOrigin[0] = camPos.x;
	sCamOrigin[1] = camPos.y;
	sCamOrigin[2] = camPos.z;

	RefreshHdrEmitScale();

	UInt32 budgetMeshes = 0;
	UInt32 budgetBytes  = 0;

	const GrassShaders* grass = TheShaderManager->Shaders.Grass;
	sAlphaMipRebuiltThisFrame = 0u;
	const bool wantGrass = isExterior && sGrassReady && sGrassFadeStart > 0.0f && grass && grass->Enabled &&
		!sGpuGrassWanted && !NewGrass::S.Enabled && !RtPathTrace::Replacing();
	const bool wantRtGrass = wantGrass && RtCore::GrassWanted();
	if (!wantRtGrass && !sGrassTuftCpu.empty()) {
		sGrassTuftCpu.clear();
		sGrassTuftCpu.shrink_to_fit();
	}
	const float pixelsPerUnit = wantGrass ? (0.5f * (float)TheRenderManager->height * TheRenderManager->projMatrix._22) : 0.0f;
	if (wantGrass && sGrassBatches.capacity() < 2048u) sGrassBatches.reserve(2048u);

	struct GrassCandidate {
		const UInt8*     pass;
		NiGeometry*      g;
		NiSourceTexture* diffTex;
		UInt32           passId;
		float            distSq;
	};
	static std::vector<GrassCandidate> sGrassCandidates;
	sGrassCandidates.clear();
	if (wantGrass && sGrassCandidates.capacity() < 2048u) sGrassCandidates.reserve(2048u);

	const bool wantLeaves = (sLeafReady || !sLeafInitAttempted) && DeferredFoliage::Live && !RtPathTrace::Replacing() && !IsMaterialDebugViewActive();
	const bool leafLampsLive = DeferredFoliage::LampsLive;
	ID3D9NvrExt* leafExt = wantLeaves ? DxvkCompute::Extension() : nullptr;

	// Camera axes in world space for SpeedTree leaf billboard expansion
	NiCamera* leafCam = (wantLeaves && WorldSceneGraph) ? WorldSceneGraph->camera : nullptr;
	float camRightW[3] = { 1.0f, 0.0f, 0.0f }, camUpW[3] = { 0.0f, 0.0f, 1.0f };
	float sunDirW[3] = { 0.0f, 0.0f, 1.0f };
	if (leafCam) {
		const auto& axes = leafCam->m_worldTransform.rot.data;
		camRightW[0] = axes[0][2]; camRightW[1] = axes[1][2]; camRightW[2] = axes[2][2];
		camUpW[0]    = axes[0][1]; camUpW[1]    = axes[1][1]; camUpW[2]    = axes[2][1];
	}
	if (TheShaderManager) {
		const D3DXVECTOR4& sd = TheShaderManager->ShaderConst.SunDir;
		const float sl = sqrtf(sd.x * sd.x + sd.y * sd.y + sd.z * sd.z);
		if (sl > 1.0e-6f) { sunDirW[0] = sd.x / sl; sunDirW[1] = sd.y / sl; sunDirW[2] = sd.z / sl; }
	}

	if (isExterior && sRing0Ready && sRing0Wanted && !IsMaterialDebugViewActive()) {
		HookTimer::Scope _htR0(HookTimer::kGdwRing0Tick);
		if (ID3D9NvrExt* r0Ext = DxvkCompute::Extension()) {
			auto flushSlot = [&](uint32_t slotIdx, const Ring0World::RawInstance& raw) -> bool {
				return sRing0InstBuf && SUCCEEDED(r0Ext->UpdateBuffer(sRing0InstBuf, slotIdx * (UINT)sizeof(GpuWorldInstance), (UINT)sizeof(GpuWorldInstance), raw.data));
			};
			if (!sRing0TickedThisFrame) {
				auto flushAll = [&](const Ring0World::RawInstance* src, uint32_t cnt) -> bool {
					return sRing0InstBuf && UploadBufferChunked(r0Ext, sRing0InstBuf, 0u, src, cnt * (UINT)sizeof(GpuWorldInstance));
				};
				sRing0Active = Ring0World::TickFrame(true, true, sCamOrigin, BuildRing0Geom, flushSlot, flushAll);
			} else if (sRing0Active) {
				Ring0World::FlushDirtySlots(flushSlot);
			}
		}
	} else if (!sRing0Wanted && Ring0World::HighWaterSlots() > 0u) {
		Ring0World::InvalidateAll();
		sRing0Active = false;
		sRing0TickedThisFrame = false;
	}

	float landClipTmp[4] = {};
	const bool skipLandFade = isExterior && OuterRingLod::HasRenderableData() &&
		OuterRingLod::GetActiveTerrainClipParams(0.0f, landClipTmp) && landClipTmp[0] > 0.0f;

	const UInt32 count = *(const UInt32*)(acc + 0x18C);
	for (UInt32 r = 0; r < count && r < 2u; r++) {
		UInt8* renderer = *(UInt8* const*)(acc + 0x174 + 4u * r);
		if (!renderer) continue;
		PassSort::PassIdNode* list = (PassSort::PassIdNode*)(renderer + 0x2C);
		if (!list->next && !list->id) continue;
		for (PassSort::PassIdNode* p = list; p; p = p->next) {
			if (skipLandFade && GpuWorldEligibility::IsLandFadePassId(p->id)) {
				UInt32 lfIdx = 0;
				if ((UInt8)ThisCall(0x00853130, renderer + 0x0C, (UInt32)p->id, &lfIdx)) {
					UInt8* grp = *(UInt8**)(renderer + 8) + lfIdx * 0x68u;
					for (unsigned b = 0; b < 5u; b++) {
						for (UInt32* node = *(UInt32**)(grp + b * 0x14u + 4u); node; node = (UInt32*)node[0]) {
							const UInt8* pass = (const UInt8*)node[2];
							if (pass) {
								sClaimedPasses.Insert(pass);
								sLandFadeSkipped++;
							}
						}
					}
				}
				continue;
			}
			const bool isClaimable = IsClaimablePassId(p->id);
			const bool isNoLight   = GpuWorldEligibility::IsClaimableNoLightPassId(p->id);
			const bool isGrass = wantGrass && (p->id >= 0x25Cu && p->id <= 0x287u);
			const bool isLeafPass = (p->id == GpuWorldEligibility::kPassLeavesAd || p->id == GpuWorldEligibility::kPassLeavesAdPt);
			const bool isLeaf = wantLeaves && isLeafPass;
			UInt32 index = 0;
			if (!isClaimable && !isNoLight && !isGrass && !isLeaf) {
				HookTimer::Scope _htUncl(HookTimer::kGdwUnclaimedScan);
				if (p->id != 0u && !(p->id >= 0x25Cu && p->id <= 0x287u)) {
					if ((UInt8)ThisCall(0x00853130, renderer + 0x0C, (UInt32)p->id, &index)) {
						UInt8* grp = *(UInt8**)(renderer + 8) + index * 0x68u;
						for (unsigned b = 0; b < 5u; b++) {
							for (UInt32* node = *(UInt32**)(grp + b * 0x14u + 4u); node; node = (UInt32*)node[0]) {
								const UInt8* pass = (const UInt8*)node[2];
								if (!pass || sClaimedPasses.Contains(pass)) continue;
								const auto* crpv = (const PointShadowForward::RenderPassView*)pass;
								const bool skipSkinSpecC = TheShaderManager && TheShaderManager->Shaders.Skin && TheShaderManager->Shaders.Skin->MuteGameHighlights;
								if (crpv->geometry && sClaimedSkinGeom.Contains(crpv->geometry) &&
									GpuWorldEligibility::IsSkinCompanionPass(p->id, skipSkinSpecC)) {
									sClaimedPasses.Insert(pass);
									continue;
								}
								if (crpv->geometry && DeferredRenderer::Live && sClaimedParallaxGeom.Contains(crpv->geometry) &&
									GpuWorldEligibility::IsParallaxCompanionPass(p->id)) {
									sClaimedPasses.Insert(pass);
									continue;
								}
								RecordUnclaimed(p->id, pass);
							}
						}
					}
				}
				continue;
			}
			if (!(UInt8)ThisCall(0x00853130, renderer + 0x0C, (UInt32)p->id, &index)) continue;
			UInt8* grp = *(UInt8**)(renderer + 8) + index * 0x68u;
			for (unsigned b = 0; b < 5u; b++) {
				for (UInt32* node = *(UInt32**)(grp + b * 0x14u + 4u); node; node = (UInt32*)node[0]) {
					const UInt8* pass = (const UInt8*)node[2];
					if (!pass) continue;
					if (isClaimable) {
						HookTimer::Scope _htClaim(HookTimer::kGdwTryClaimPass);
						if (!TryClaimPass(pass, p->id, budgetMeshes, budgetBytes, isExterior)) {
							if (!sClaimedPasses.Contains(pass)) RecordUnclaimed(p->id, pass);
						}
						continue;
					}
					if (isNoLight) {
						HookTimer::Scope _htNoLight(HookTimer::kGdwTryClaimNoLight);
						if (!TryClaimNoLightPass(pass, p->id, budgetMeshes, budgetBytes, isExterior)) {
							if (!sClaimedPasses.Contains(pass)) RecordUnclaimed(p->id, pass);
						}
						continue;
					}
					if (isLeaf) {
						HookTimer::Scope _htLeaf(HookTimer::kGdwGrassLeaf);
						if (!sLeafReady && !EnsureLeafInitialized()) {
							sLeafFallback++;
							RecordUnclaimed(p->id, pass);
							continue;
						}
						const auto* rpv = (const PointShadowForward::RenderPassView*)pass;
						const bool hasPtLight = (rpv->numLights > 0u && rpv->lights && rpv->lights[0] && rpv->lights[0]->bPointLight);
						if (!GpuWorldEligibility::IsClaimableLeafPass(p->id, leafLampsLive, hasPtLight)) {
							sLeafFallback++;
							RecordUnclaimed(p->id, pass);
							continue;
						}
						NiGeometry* lg = *(NiGeometry* const*)pass;
						if (!lg || !lg->geomData || !lg->geomData->m_pkBuffData || sLeafInstances.size() >= kMaxLeafInstances) {
							sLeafFallback++;
							continue;
						}
						const NiShadeProperty* lshade = (const NiShadeProperty*)lg->propertyState.m_spShadeProperty;
						if (!lshade || *(const UInt32*)lshade != kVtblSpeedTreeLeafProp) {
							sLeafFallback++;
							continue;
						}
						const SpeedTreeLeafShaderProperty* st = (const SpeedTreeLeafShaderProperty*)lshade;
						const float* leafBase = st->leafData ? st->leafData->leafBase : nullptr;
						const BSTreeNode* tree = (lg->m_parent && lg->m_parent->m_parent) ? (const BSTreeNode*)lg->m_parent->m_parent : nullptr;
						NiSourceTexture* ltex = (tree && tree->TreeModel) ? (NiSourceTexture*)tree->TreeModel->LeavesTexture : nullptr;
						if (!leafBase || !ltex || st->fAlpha < 0.999f || st->fFadeAlpha < 0.01f) {
							sLeafFallback++;
							continue;
						}
						const NiAlphaProperty* lalpha = lg->propertyState.m_spAlphaProperty;
						if (lalpha && (lalpha->flags & NiAlphaProperty::ALPHA_BLEND_MASK)) {
							sLeafFallback++;
							continue;
						}
						UINT diffSlot = 0u;
						if (!RegisterSourceTexture(ltex, diffSlot)) { sLeafFallback++; continue; }
						UInt32 tblOff = 0u, tblCnt = 0u;
						if (!UploadLeafTable(leafExt, leafBase, tblOff, tblCnt)) { sLeafFallback++; continue; }
						const NiGeometryBufferData* lbd = lg->geomData->m_pkBuffData;
						const IDirect3DVertexBuffer9* lvb0 = (lbd && lbd->StreamCount > 0u && lbd->VBChip && lbd->VBChip[0]) ? lbd->VBChip[0]->VB : nullptr;
						if (!lbd || !lvb0 || !lbd->IB) { sLeafFallback++; continue; }
						const MeshKey lkey = { lbd, lvb0, lbd->IB, lbd->VertCount, lbd->TriCount, lbd->BaseVertexIndex, 4u, 0ull };
						CachedLeafMesh lm;
						auto lmit = sLeafMeshCache.find(lkey);
						if (lmit != sLeafMeshCache.end()) {
							lmit->second.lastUsedFrame = sInnerFrameSeq;
							lm = lmit->second;
						} else {
							if (!UploadLeafMesh(leafExt, lbd, lm)) { sLeafFallback++; continue; }
							lm.lastUsedFrame = sInnerFrameSeq;
							sLeafMeshCache[lkey] = lm;
						}
						const NiTransform& xf = lg->m_worldTransform;
						const float sc = xf.scale;
						const auto& mr = xf.rot.data;
						GpuLeafInstance li = {};
						li.row0[0] = mr[0][0] * sc; li.row0[1] = mr[0][1] * sc; li.row0[2] = mr[0][2] * sc;
						li.row0[3] = (float)((double)xf.pos.x - sCamOrigin[0]);
						li.row1[0] = mr[1][0] * sc; li.row1[1] = mr[1][1] * sc; li.row1[2] = mr[1][2] * sc;
						li.row1[3] = (float)((double)xf.pos.y - sCamOrigin[1]);
						li.row2[0] = mr[2][0] * sc; li.row2[1] = mr[2][1] * sc; li.row2[2] = mr[2][2] * sc;
						li.row2[3] = (float)((double)xf.pos.z - sCamOrigin[2]);
						auto toModel = [&](const float w[3], float out[3]) {
							const float tx = mr[0][0] * w[0] + mr[1][0] * w[1] + mr[2][0] * w[2];
							const float ty = mr[0][1] * w[0] + mr[1][1] * w[1] + mr[2][1] * w[2];
							const float tz = mr[0][2] * w[0] + mr[1][2] * w[1] + mr[2][2] * w[2];
							const float len = sqrtf(tx * tx + ty * ty + tz * tz);
							if (len > 1.0e-6f) { out[0] = tx / len; out[1] = ty / len; out[2] = tz / len; }
							else { out[0] = w[0]; out[1] = w[1]; out[2] = w[2]; }
						};
						toModel(camRightW, li.camRightModel);
						toModel(camUpW, li.camUpModel);
						toModel(sunDirW, li.sunDirModel);
						const bool lAlphaTest = lalpha && (lalpha->flags & NiAlphaProperty::TEST_ENABLE_MASK) != 0u;
						li.camRightModel[3] = lAlphaTest ? ((float)lalpha->alphaTestRef / 255.0f) : 0.35f;
						li.camUpModel[3] = std::clamp(st->fFadeAlpha, 0.0f, 1.0f);
						li.sunDirModel[3] = 0.0f;
						UInt32 lFlags = (lAlphaTest ? 4u : 0u) | (isExterior ? 8u : 0u);
						li.geom[0] = lm.firstIndex;
						li.geom[1] = lm.indexCount;
						li.geom[2] = lm.vertexOffset;
						li.geom[3] = lFlags;
						li.tex[0] = diffSlot;
						li.tex[1] = tblOff;
						li.tex[2] = tblCnt;
						const UInt32 instIdx = (UInt32)sLeafInstances.size();
						sLeafInstances.push_back(li);
						DrawIndexedIndirectCmd cmd = {};
						cmd.indexCount    = lm.indexCount;
						cmd.instanceCount = 1u;
						cmd.firstIndex    = lm.firstIndex;
						cmd.vertexOffset  = (SInt32)lm.vertexOffset;
						cmd.firstInstance = instIdx;
						sLeafIndirectCmds.push_back(cmd);
						sClaimedLeafPasses.Insert(pass);
						sLeafClaimed++;
						continue;
					}
					HookTimer::Scope _htGrassCand(HookTimer::kGdwGrassLeaf);
					NiGeometry* g = *(NiGeometry* const*)pass;
					if (!g || !g->geomData || !g->geomData->m_pkBuffData) { sGrassFallback++; continue; }
					const NiGeometryData* gd = g->geomData;
					const NiGeometryBufferData* bd = gd->m_pkBuffData;
					NiShadeProperty* shade = (NiShadeProperty*)g->GetProperty(NiProperty::kType_Shade);
					if (!shade || shade->m_eShaderType != NiShadeProperty::kProp_TallGrass) { sGrassFallback++; continue; }
					NiSourceTexture* diffTex = *(NiSourceTexture* const*)((const UInt8*)shade + 0x84);

					auto it = sGrassPatchCache.find(g);
					if (it == sGrassPatchCache.end()) { sGrassFallback++; continue; }
					CachedGrassPatch& patch = it->second;
					if (patch.geomData != gd || patch.buffData != bd ||
						patch.vertCount != gd->m_usVertices || patch.diffuseTex != diffTex ||
						patch.templateMeshEpoch != sGrassMeshEpoch ||
						(wantRtGrass && (!patch.hasCpuTufts || patch.tuftOffset + patch.tuftCount > sGrassTuftCpu.size()))) {
						static bool sLoggedGrassInv = false;
						if (!sLoggedGrassInv) {
							sLoggedGrassInv = true;
							Logger::Log("UNOFFICIAL GpuDrivenWorld: grass patch invalidated (gd=%d bd=%d vc=%d tex=%d epoch=%d)",
								patch.geomData != gd ? 1 : 0, patch.buffData != bd ? 1 : 0,
								patch.vertCount != gd->m_usVertices ? 1 : 0, patch.diffuseTex != diffTex ? 1 : 0,
								patch.templateMeshEpoch != sGrassMeshEpoch ? 1 : 0);
						}
						const UInt32 freeCnt = patch.allocTuftCount ? patch.allocTuftCount : patch.tuftCount;
						if (freeCnt > 0u) {
							sGrassTuftAlloc.Free(patch.tuftOffset, freeCnt);
							sGrassTuftCursor = sGrassTuftAlloc.cursor;
						}
						sGrassPatchCache.erase(it);
						sGrassFallback++;
						continue;
					}
					// Sync live TallGrassGroup mutations (Add / RemoveTerrainChunk) directly in-place without D3D9 fallback
					{
						const NiPoint4* liveData = nullptr;
						UInt32 liveCount = 0u;
						if (TryReadTallGrassGroup(g, liveData, liveCount)) {
							if (liveCount == 0u) {
								patch.tuftCount = 0u;
								patch.tuftHash  = 0ull;
								patch.lastSeenFrame = sInnerFrameSeq;
								if (patch.templateMesh) {
									patch.templateMesh->lastUsedFrame = sInnerFrameSeq;
									patch.templateMesh->lastMainFrame = sInnerFrameSeq;
								}
								sClaimedGrassPasses.Insert(pass);
								continue;
							}
							const UInt64 liveHash = HashGrassTufts(liveData, liveCount);
							if (liveCount != patch.tuftCount || liveHash != patch.tuftHash) {
								ID3D9NvrExt* grassExt = DxvkCompute::Extension();
								const uint32_t oldOff   = patch.tuftOffset;
								const uint32_t oldAlloc = patch.allocTuftCount ? patch.allocTuftCount : patch.tuftCount;
								uint32_t dstOff = oldOff;
								uint32_t dstAlloc = oldAlloc;
								bool allocOk = (grassExt != nullptr);
								bool freedOld = false;
								bool allocNew = false;
								if (allocOk && liveCount > oldAlloc) {
									if (oldAlloc > 0u) {
										sGrassTuftAlloc.Free(oldOff, oldAlloc);
										sGrassTuftCursor = sGrassTuftAlloc.cursor;
										freedOld = true;
									}
									if (sGrassTuftAlloc.Alloc(liveCount, dstOff)) {
										dstAlloc = liveCount;
										sGrassTuftCursor = sGrassTuftAlloc.cursor;
										allocNew = true;
									} else {
										allocOk = false;
									}
								}
								if (allocOk && UploadBufferChunked(grassExt, sGrassTuftBuf, dstOff * 16u, liveData, liveCount * 16u)) {
									patch.tuftOffset     = dstOff;
									patch.allocTuftCount = dstAlloc;
									patch.tuftCount      = liveCount;
									patch.tuftHash       = liveHash;
									ComputeGrassPatchBounds(liveData, liveCount, patch.tuftBoundRadius, patch.center, patch.patchRadius);
									if (wantRtGrass) {
										const size_t need = (size_t)dstOff + (size_t)liveCount;
										if (sGrassTuftCpu.size() < need) sGrassTuftCpu.resize(need);
										std::memcpy(sGrassTuftCpu.data() + dstOff, liveData, (size_t)liveCount * sizeof(NiPoint4));
										patch.hasCpuTufts = true;
									} else {
										patch.hasCpuTufts = false;
									}
								} else {
									if (allocNew) {
										sGrassTuftAlloc.Free(dstOff, dstAlloc);
										sGrassTuftCursor = sGrassTuftAlloc.cursor;
									} else if (!freedOld && oldAlloc > 0u) {
										sGrassTuftAlloc.Free(oldOff, oldAlloc);
										sGrassTuftCursor = sGrassTuftAlloc.cursor;
									}
									sGrassPatchCache.erase(it);
									sGrassFallback++;
									continue;
								}
							}
						}
					}
					if (patch.templateMesh) {
						patch.templateMesh->lastUsedFrame = sInnerFrameSeq;
						patch.templateMesh->lastMainFrame = sInnerFrameSeq;
					}
					patch.lastSeenFrame = sInnerFrameSeq;
					const float dcx = patch.center[0] - (float)sCamOrigin[0];
					const float dcy = patch.center[1] - (float)sCamOrigin[1];
					const float dcz = patch.center[2] - (float)sCamOrigin[2];
					sGrassCandidates.push_back({ pass, g, diffTex, (UInt32)p->id, dcx * dcx + dcy * dcy + dcz * dcz });
				}
			}
		}
	}

	if (wantGrass && !sGrassCandidates.empty()) {
		HookTimer::Scope _htGrassBuild(HookTimer::kGdwGrassLeaf);
		// Sort grass candidates front-to-back BEFORE applying caps or forwarding to RtCore, so
		// foreground grass never flips to D3D9 fallback or loses RT shadows when rotating the camera.
		std::sort(sGrassCandidates.begin(), sGrassCandidates.end(),
			[](const GrassCandidate& a, const GrassCandidate& b) { return a.distSq < b.distSq; });

		for (const GrassCandidate& cand : sGrassCandidates) {
			auto it = sGrassPatchCache.find(cand.g);
			if (it == sGrassPatchCache.end()) { sGrassFallback++; continue; }
			CachedGrassPatch& patch = it->second;
			const NiGeometryData* gd = cand.g->geomData;

			if (wantRtGrass && cand.passId <= 0x283u && patch.hasCpuTufts && patch.vertsPerTuft > 0u &&
				patch.tuftCount > 0u && patch.tuftOffset + patch.tuftCount <= sGrassTuftCpu.size()) {
				NiDX9TextureData* rd = cand.diffTex ? cand.diffTex->GetDX9RendererData() : nullptr;
				IDirect3DBaseTexture9* dTex = rd ? rd->dTexture : nullptr;
				if (dTex) {
					RtCore::NoteGrass(cand.g, dTex,
						(const float*)(sGrassTuftCpu.data() + patch.tuftOffset),
						(std::min)((UINT)patch.tuftCount, (UINT)NewGrass::kTufts),
						patch.vertsPerTuft, patch.scaleMask, patch.rawAlphaRef);
				}
			}

			// Coarse fade-distance pre-filter: patches completely past fadeStart+fadeRange+patchRadius
			// are 100% invisible (distFade==0). Claim the pass so D3D9 skips it too without burning a GPU batch.
			if (sGrassFadeStart > 100.0f) {
				const float maxVis = sGrassFadeStart + sGrassFadeRange + patch.patchRadius + 128.0f;
				if (cand.distSq > maxVis * maxVis) {
					sClaimedGrassPasses.Insert(cand.pass);
					continue;
				}
			}

			if (sGrassBatches.size() >= kMaxGrassBatches || sGrassTufts + patch.tuftCount > 2u * kMaxGrassVisPerBucket) {
				sGrassFallback++;
				continue;
			}

			UINT diffSlot = 0u;
			// Match GpuGrassCard.frag's fuller 0.72x grass cutout threshold so Castano alpha mips preserve denser blade coverage
			const float grassCovRef = (std::max)(patch.alphaRef * 0.72f, 0.12f);
			const bool normEnabled = grass->NormalMaps.Enabled && patch.normalTex != nullptr;
			UINT normSlot = 0u;
			if (patch.cachedTexEpoch == sBindlessTexEpoch && patch.cachedCovRef == grassCovRef &&
				patch.cachedNormEnabled == normEnabled && (!cand.diffTex || patch.cachedDiffSlot != 0u)) {
				diffSlot = patch.cachedDiffSlot;
				normSlot = patch.cachedNormSlot;
				sTexCacheHits++;
			} else {
				bool alphaMipDeferred = false;
				if (cand.diffTex && !RegisterAlphaCoverageTexture(cand.diffTex, grassCovRef, true, diffSlot, &alphaMipDeferred)) { sGrassFallback++; continue; }
				if (normEnabled)
					RegisterRawTexture(patch.normalTex, normSlot);
				patch.cachedDiffSlot = diffSlot;
				patch.cachedNormSlot = normSlot;
				// If Castano alpha-mip rebuild hit the per-frame cap, retry next frame instead of permanently caching the raw texture
				patch.cachedTexEpoch = alphaMipDeferred ? 0u : sBindlessTexEpoch;
				patch.cachedCovRef = grassCovRef;
				patch.cachedNormEnabled = normEnabled;
			}
			patch.lastSeenFrame = sInnerFrameSeq;

			float lodX = 0.0f, lodY = 0.0f;
			if (grass->LOD.Enabled) {
				const float detail = 1.0f + grass->LOD.DetailStrength * (std::min)((float)gd->m_usVertices / grass->LOD.DetailVertices, 1.0f);
				lodX = (std::max)(gd->m_kBound.Radius, 0.0f) * pixelsPerUnit / grass->LOD.FadePixels;
				lodY = grass->LOD.MinPixels * detail / grass->LOD.FadePixels;
			}

			UInt32 chunkFadeByte = 255u;
			if (patch.firstSeenMs != 0ull) {
				const UInt64 nowMs = GetTickCount64();
				const UInt64 elapsed = (nowMs > patch.firstSeenMs) ? (nowMs - patch.firstSeenMs) : 0ull;
				if (elapsed < 300ull) {
					chunkFadeByte = (std::clamp)((UInt32)((elapsed * 255ull) / 300ull), (UInt32)1u, (UInt32)255u);
				} else {
					patch.firstSeenMs = 0ull;
				}
			}

			GpuGrassBatch batch = {};
			batch.scaleMask[0]   = patch.scaleMask[0];
			batch.scaleMask[1]   = patch.scaleMask[1];
			batch.scaleMask[2]   = patch.scaleMask[2];
			batch.scaleMask[3]   = patch.tuftBoundRadius;
			batch.lodBatch[0]    = lodX;
			batch.lodBatch[1]    = lodY;
			batch.lodBatch[2]    = GrassCardLod::PackHalf2x16Float(patch.bminZ, patch.heightSpan);
			batch.lodBatch[3]    = patch.alphaRef;
			batch.geom[0]        = patch.firstIndex;
			batch.geom[1]        = patch.indexCount;
			batch.geom[2]        = patch.vertexOffset;
			batch.geom[3]        = (UInt32)(patch.variant & 3u)
				| (patch.twoSided ? 4u : 0u)
				| (patch.hasVColor ? 8u : 0u)
				| (patch.isStatic ? 16u : 0u)
				| (((UInt32)(patch.smpIdx & 3u)) << 5u)
				| ((patch.lod1IndexCount > 0u) ? 128u : 0u)
				| ((patch.lod2IndexCount > 0u) ? 256u : 0u)
				| ((chunkFadeByte & 0xFFu) << 16u);
			batch.texAndTufts[0] = diffSlot;
			batch.texAndTufts[1] = normSlot;
			batch.texAndTufts[2] = patch.tuftOffset;
			batch.texAndTufts[3] = patch.tuftCount;

			sGrassBatches.push_back(batch);
			sGrassBatchLods.push_back({
				patch.lod1FirstIndex, patch.lod1IndexCount, patch.lod1VertexOffset,
				patch.lod2FirstIndex, patch.lod2IndexCount, patch.lod2VertexOffset
			});
			sGrassBatchDistSq.push_back(cand.distSq);
			sClaimedGrassPasses.Insert(cand.pass);
			sGrassClaimed++;
			sGrassTufts += patch.tuftCount;
			sGrassMaxBatchTufts = (std::max)(sGrassMaxBatchTufts, patch.tuftCount);
		}
	}

	if (wantGrass) {
		HookTimer::Scope _htGrassSort(HookTimer::kGdwGrassLeaf);
		if ((sInnerFrameSeq % 120u) == 0u && sGrassPatchCache.size() > 64u) {
			const float keepDist = (sGrassFadeStart > 100.0f) ? (sGrassFadeStart + sGrassFadeRange + 2048.0f) : 16384.0f;
			for (auto it = sGrassPatchCache.begin(); it != sGrassPatchCache.end(); ) {
				const UInt32 unseen = sInnerFrameSeq - it->second.lastSeenFrame;
				const float dx = it->second.center[0] - (float)sCamOrigin[0];
				const float dy = it->second.center[1] - (float)sCamOrigin[1];
				const float dz = it->second.center[2] - (float)sCamOrigin[2];
				const float lim = keepDist + it->second.patchRadius;
				const bool farAway = (dx * dx + dy * dy + dz * dz) > (lim * lim);
				// Keep nearby behind-camera patches cached so turning around never triggers D3D9 fallback pops
				// and 360-degree scene tuft counts remain camera-rotation-invariant.
				if ((farAway && unseen > 300u) || unseen > 1800u) {
					const UInt32 freeCnt = it->second.allocTuftCount ? it->second.allocTuftCount : it->second.tuftCount;
					if (freeCnt > 0u) {
						sGrassTuftAlloc.Free(it->second.tuftOffset, freeCnt);
						sGrassTuftCursor = sGrassTuftAlloc.cursor;
					}
					it = sGrassPatchCache.erase(it);
				} else {
					++it;
				}
			}
		}
		if (!sGrassBatches.empty()) {
			// Partition back-culled vs two-sided and sort front-to-back within each group for Early-Z
			static std::vector<UInt32> sOrder;
			static std::vector<GpuGrassBatch> sSorted;
			static std::vector<GrassBatchLodGeom> sSortedLods;
			sOrder.resize(sGrassBatches.size());
			for (size_t i = 0u; i < sOrder.size(); i++) sOrder[i] = (UInt32)i;
			std::sort(sOrder.begin(), sOrder.end(), [&](UInt32 a, UInt32 b) {
				const bool ta = (sGrassBatches[a].geom[3] & 4u) != 0u;
				const bool tb = (sGrassBatches[b].geom[3] & 4u) != 0u;
				if (ta != tb) return !ta;
				return sGrassBatchDistSq[a] < sGrassBatchDistSq[b];
			});
			sSorted.resize(sGrassBatches.size());
			sSortedLods.resize(sGrassBatchLods.size());
			UInt32 backCnt = 0u;
			for (size_t i = 0u; i < sOrder.size(); i++) {
				sSorted[i]     = sGrassBatches[sOrder[i]];
				sSortedLods[i] = sGrassBatchLods[sOrder[i]];
				if ((sSorted[i].geom[3] & 4u) == 0u) backCnt++;
			}
			sGrassBatches.swap(sSorted);
			sGrassBatchLods.swap(sSortedLods);
			sGrassBackBatches = backCnt;
			sGrassTwoBatches  = (UInt32)sGrassBatches.size() - backCnt;

			const size_t nBatches = sGrassBatches.size();
			static std::vector<UInt32> sBatchVisBase;
			sBatchVisBase.resize(nBatches);
			UInt32 totalTufts = 0u;
			sGrassChunks.clear();
			for (size_t i = 0u; i < nBatches; i++) {
				sBatchVisBase[i] = totalTufts;
				const UInt32 tc = sGrassBatches[i].texAndTufts[3];
				totalTufts += tc;
				for (UInt32 off = 0u; off < tc; off += 64u) {
					if ((sGrassChunks.size() >> 1u) >= kMaxGrassChunks) break;
					sGrassChunks.push_back((UInt32)i);
					sGrassChunks.push_back(off);
				}
			}
			sGrassChunkCount = (UInt32)(sGrassChunks.size() >> 1u);

			// 4 front-to-back distance rings (0=near LOD0, 1=mid LOD0, 2=LOD1, 3=LOD2)
			sGrassInitCmds.resize(kGrassRingCount * nBatches);
			sGrassShadowInitCmds.resize(nBatches);
			sGrassShadowNearInitCmds.resize(nBatches);
			for (size_t i = 0u; i < nBatches; i++) {
				const GpuGrassBatch& b = sGrassBatches[i];
				const GrassBatchLodGeom& lod = sGrassBatchLods[i];
				const bool hasLod1 = (lod.lod1IndexCount > 0u);
				const bool hasLod2 = (lod.lod2IndexCount > 0u);

				for (UInt32 r = 0u; r < kGrassRingCount; r++) {
					DrawIndexedIndirectCmd& cmd = sGrassInitCmds[(size_t)r * nBatches + i];
					if (r == 2u && hasLod1) {
						cmd.firstIndex   = lod.lod1FirstIndex;
						cmd.indexCount   = lod.lod1IndexCount;
						cmd.vertexOffset = (SInt32)lod.lod1VertexOffset;
					} else if (r == 3u && hasLod2) {
						cmd.firstIndex   = lod.lod2FirstIndex;
						cmd.indexCount   = lod.lod2IndexCount;
						cmd.vertexOffset = (SInt32)lod.lod2VertexOffset;
					} else if (r == 3u && hasLod1) {
						cmd.firstIndex   = lod.lod1FirstIndex;
						cmd.indexCount   = lod.lod1IndexCount;
						cmd.vertexOffset = (SInt32)lod.lod1VertexOffset;
					} else {
						cmd.firstIndex   = b.geom[0];
						cmd.indexCount   = b.geom[1];
						cmd.vertexOffset = (SInt32)b.geom[2];
					}
					cmd.instanceCount = 0u;
					cmd.firstInstance = r * totalTufts + sBatchVisBase[i];
				}

				// Near shadow cascade (MapNear) uses LOD1 (falling back to LOD0) for crisp foreground clump shadows;
				// mid/far cascades route to LOD2 (falling back to LOD1, then LOD0).
				DrawIndexedIndirectCmd& nscmd = sGrassShadowNearInitCmds[i];
				nscmd.firstIndex    = hasLod1 ? lod.lod1FirstIndex   : b.geom[0];
				nscmd.indexCount    = hasLod1 ? lod.lod1IndexCount   : b.geom[1];
				nscmd.vertexOffset  = (SInt32)(hasLod1 ? lod.lod1VertexOffset : b.geom[2]);
				nscmd.instanceCount = 0u;
				nscmd.firstInstance = sBatchVisBase[i];

				DrawIndexedIndirectCmd& scmd = sGrassShadowInitCmds[i];
				const bool useLod2 = hasLod2;
				const bool useLod1 = !useLod2 && hasLod1;
				scmd.firstIndex    = useLod2 ? lod.lod2FirstIndex   : (useLod1 ? lod.lod1FirstIndex   : b.geom[0]);
				scmd.indexCount    = useLod2 ? lod.lod2IndexCount   : (useLod1 ? lod.lod1IndexCount   : b.geom[1]);
				scmd.vertexOffset  = (SInt32)(useLod2 ? lod.lod2VertexOffset : (useLod1 ? lod.lod1VertexOffset : b.geom[2]));
				scmd.instanceCount = 0u;
				scmd.firstInstance = sBatchVisBase[i];
			}
		}
		sGrassActive = !sGrassBatches.empty();
		sGrassAllClaimed = sGrassActive && (sGrassFallback == 0u);
	}

	LARGE_INTEGER t1;
	QueryPerformanceCounter(&t1);
	const float beginMs = sQpcInvMs > 0.0 ? (float)((double)(t1.QuadPart - t0.QuadPart) * sQpcInvMs) : 0.0f;

	Active = !sInstances.empty();
	sLeafActive = !sLeafInstances.empty() && sLeafReady;
	sRing0Active = sRing0Active && sRing0Ready && (Ring0World::HighWaterSlots() > 0u);
	if (sUnclaimedN > 1u) {
		std::sort(sUnclaimed, sUnclaimed + sUnclaimedN,
			[](const UnclaimedPassStat& a, const UnclaimedPassStat& b) { return a.count > b.count; });
	}
	const Ring0World::Stats r0st = Ring0World::GetStats();
	Stats.claimed        = sClaimedCount;
	Stats.skinnedClaimed = sSkinnedClaimed;
	Stats.skinnedParts   = sSkinnedParts;
	Stats.fallbackPasses = sFallbackCount;
	Stats.cachedMeshes   = (unsigned)sMeshCache.size();
	Stats.textureSlots   = sTextureSlots;
	Stats.texRegCalls    = sTexRegCalls;
	Stats.texCacheHits   = sTexCacheHits;
	Stats.grassClaimed   = sGrassClaimed;
	Stats.grassTufts     = sGrassTufts;
	Stats.grassFallback  = sGrassFallback;
	Stats.grassMs        = 0.0f;
	Stats.leafClaimed    = sLeafClaimed;
	Stats.leafFallback   = sLeafFallback;
	Stats.companionFogClaimed = sCompanionFogClaimed;
	Stats.companionEnvClaimed = sCompanionEnvClaimed;
	Stats.noLightClaimed = sNoLightClaimed;
	Stats.ring0Cells     = r0st.cells;
	Stats.ring0Refs      = r0st.refs;
	Stats.ring0WholeRefs = r0st.wholeRefs;
	Stats.ring0Geoms     = r0st.geoms;
	Stats.ring0Claimed   = sRing0Claimed;
	Stats.ring0AccumSkipped = sRing0AccumSkipped;
	Stats.ring0Demoted   = r0st.demoted;
	Stats.ring0Ms        = 0.0f;
	Stats.unclaimedCount = (std::min)(sUnclaimedN, (UInt32)8u);
	for (unsigned i = 0u; i < Stats.unclaimedCount; i++) Stats.unclaimed[i] = sUnclaimed[i];
	Stats.beginMs        = beginMs;
	std::memcpy(Stats.fallbackReasons, sFallbackReasons, sizeof(Stats.fallbackReasons));
	std::memcpy(Stats.skipFl0Bits, sSkipFl0Bits, sizeof(Stats.skipFl0Bits));
	std::memcpy(Stats.skipFl1Bits, sSkipFl1Bits, sizeof(Stats.skipFl1Bits));
	Stats.active         = Active;
	sLastCellStats       = Stats;
	sBeginMsSum         += beginMs;
}

void EndList() {
	Active = false;
	sLeafActive = false;
	sRing0Active = false;
	sRing0TickedThisFrame = false;
	sRing0AccumSkipped = 0u;
	sListReady = false;
	sPendingPayload.valid = false;
	sClaimedPasses.Clear();
	sClaimedLeafPasses.Clear();
}

bool HasDeferredPayload() {
	return sPendingPayload.valid;
}

bool ShouldRenderWorld() {
	return Active || sLeafActive || sRing0Active || (sListReady && sWanted && sReady && sAssetExt != nullptr &&
		TheShaderManager && TheShaderManager->GameState.isExterior && DeferredRenderer::SunRuns() &&
		OnePassDepth::Mode == 0 && !IsMaterialDebugViewActive());
}

bool IsOuterActive() {
	return sWanted && sReady && sAssetExt != nullptr && OnePassDepth::Mode == 0 &&
		(!TheShaderManager || (TheShaderManager->GameState.isExterior && DeferredRenderer::SunRuns())) &&
		!IsMaterialDebugViewActive() && OuterRingLod::HasRenderableData();
}

UInt32 ResolveGeometryRefFid(const NiGeometry* geometry) {
	return geometry ? SafeResolveGeometryRefFid(geometry) : 0u;
}

bool IsOuterRefCovered(UInt32 refFid) {
	return OuterRingLod::IsRefCoveredByOuter(refFid);
}

void NotifyNearRefDrawn(UInt32 refFid) {
	OuterRingLod::NotifyNearRefDrawn(refFid);
}

void RegisterGrassIniSetting(GameSetting* setting) {
	if (!setting || !setting->Name) return;
	if (strcmp(setting->Name, "fGrassStartFadeDistance:Grass") == 0) sIniGrassStart = setting;
	else if (strcmp(setting->Name, "fGrassFadeRange:Grass") == 0) sIniGrassRange = setting;
}

bool ShouldSkipPass(const void* pass) {
	if (!pass) return false;
	if ((Active || sRing0Active || sLandFadeSkipped > 0u) && sClaimedPasses.Contains(pass)) return true;
	if (Active) {
		const auto* rpv = (const PointShadowForward::RenderPassView*)pass;
		if (rpv->geometry) {
			if (rpv->passEnum >= 0x14Au && rpv->passEnum <= 0x153u && sClaimedAdGeom.Contains(rpv->geometry))
				return true;
			if (!((const UInt8*)pass)[7] && rpv->passEnum >= 0x17Fu && rpv->passEnum <= 0x1BAu && sClaimedL30Geom.Contains(rpv->geometry))
				return true;
			const bool skipSkinSpecS = TheShaderManager && TheShaderManager->Shaders.Skin && TheShaderManager->Shaders.Skin->MuteGameHighlights;
			if (sClaimedSkinGeom.Contains(rpv->geometry) && GpuWorldEligibility::IsSkinCompanionPass(rpv->passEnum, skipSkinSpecS))
				return true;
			if (DeferredRenderer::Live && sClaimedParallaxGeom.Contains(rpv->geometry) && GpuWorldEligibility::IsParallaxCompanionPass(rpv->passEnum))
				return true;
		}
	}
	if (sBlendActive && sClaimedBlendPasses.Contains(pass)) return true;
	if (sGrassActive && sClaimedGrassPasses.Contains(pass)) return true;
	if (sLeafActive && sClaimedLeafPasses.Contains(pass)) return true;
	return false;
}

void RenderWorld(IDirect3DDevice9* dev) {
	HookTimer::Scope _htRenderWorld(HookTimer::kGdwRenderWorld);
	sPendingPayload.valid = false;
	const bool isExterior = TheShaderManager && TheShaderManager->GameState.isExterior;
	const bool outerEnvOk = isExterior && DeferredRenderer::SunRuns() && OnePassDepth::Mode == 0 && !IsMaterialDebugViewActive();
	if (sWanted && sAssetExt && sReady && outerEnvOk && !sOuterTickedThisFrame && CapturedNormals::InSpan && dev) {
		bool outerBindlessFull = false;
		OuterRingLod::Tick(dev, sAssetExt, &outerBindlessFull);
		sOuterTickedThisFrame = true;
		if (outerBindlessFull) sBindlessHitFull = true;
	}

	const bool hasNear   = Active && !sInstances.empty();
	const bool hasRing0  = sRing0Active && sRing0Ready && (Ring0World::HighWaterSlots() > 0u) && sRing0InstBuf && sRing0FrameBuf && sRing0IndirectBuf && sRing0CountBuf;
	const bool hasLeaves = sLeafActive && sLeafReady && !sLeafInstances.empty() && sLeafDrawPipe != nullptr;
	const bool hasOuter  = sWanted && sAssetExt && outerEnvOk && OuterRingLod::HasRenderableData();
	auto unclaimWorld = [&]() {
		Active = false;
		sLeafActive = false;
		sRing0Active = false;
		sClaimedPasses.Clear();
		sClaimedAdGeom.Clear();
		sClaimedL30Geom.Clear();
		sClaimedSkinGeom.Clear();
		sClaimedParallaxGeom.Clear();
		sClaimedBlendPasses.Clear();
		sBlendActive = false;
		sBlendFrameValid = false;
		sClaimedLeafPasses.Clear();
		Stats.active = false;
	};
	if ((!hasNear && !hasRing0 && !hasOuter && !hasLeaves) || !sReady || !CapturedNormals::InSpan || !dev) {
		if (Active || sLeafActive || sRing0Active) unclaimWorld();
		return;
	}

	if (sQpcInvMs == 0.0) {
		LARGE_INTEGER freq;
		QueryPerformanceFrequency(&freq);
		sQpcInvMs = freq.QuadPart > 0 ? (1000.0 / (double)freq.QuadPart) : 0.0;
	}
	LARGE_INTEGER rt0Start;
	QueryPerformanceCounter(&rt0Start);

	ComPtr<IDirect3DSurface9> rt0, ds;
	if (FAILED(dev->GetRenderTarget(0, &rt0.ptr)) || !rt0.ptr) { unclaimWorld(); return; }
	if (FAILED(dev->GetDepthStencilSurface(&ds.ptr)) || !ds.ptr) { unclaimWorld(); return; }

	IDirect3DSurface9* rt1 = CapturedNormals::AlbedoDrawSurface();
	IDirect3DSurface9* rt2 = CapturedNormals::MaterialDrawSurface();
	IDirect3DSurface9* rt3 = CapturedNormals::DrawSurface();
	if (!rt1 || !rt2 || !rt3) { unclaimWorld(); return; }

	D3DSURFACE_DESC d0 = {}, d1 = {};
	if (FAILED(rt0.ptr->GetDesc(&d0)) || FAILED(rt1->GetDesc(&d1)) ||
		d0.Width != d1.Width || d0.Height != d1.Height || d0.MultiSampleType != d1.MultiSampleType) {
		unclaimWorld();
		return;
	}

	static GpuTimer gdwWorldTimer("  GDW: world indirect");
	GpuProfileScope gdwWorldGpu(gdwWorldTimer, dev);

	D3DVIEWPORT9 sceneVp = {};
	RenderRect::ResolveSceneViewport(dev, false, false, sceneVp);
	const UINT activeX = sceneVp.X;
	const UINT activeY = sceneVp.Y;
	const UINT activeW = sceneVp.Width  ? sceneVp.Width  : d0.Width;
	const UINT activeH = sceneVp.Height ? sceneVp.Height : d0.Height;
	if (!activeW || !activeH) { unclaimWorld(); return; }

	const bool reversed = TheRenderManager->IsReversedDepth();
	NiCamera* cam = WorldSceneGraph ? WorldSceneGraph->camera : nullptr;
	if (!cam) { unclaimWorld(); return; }
	if (!hasNear) {
		const NiPoint3& camPos = cam->m_worldTransform.pos;
		sCamOrigin[0] = camPos.x;
		sCamOrigin[1] = camPos.y;
		sCamOrigin[2] = camPos.z;
	}

	D3DXMATRIX camRelVP;
	BuildCameraRelVP(cam, NiDX9Renderer::GetSingleton()->projMatrix, camRelVP);

	GpuWorldFrame frame = {};
	for (int c = 0; c < 4; c++) {
		frame.vpRows[c][0] = camRelVP.m[0][c];
		frame.vpRows[c][1] = camRelVP.m[1][c];
		frame.vpRows[c][2] = camRelVP.m[2][c];
		frame.vpRows[c][3] = camRelVP.m[3][c];
	}

	// Frustum planes (left, right, bottom, top, near, far)
	const float pL[4] = { frame.vpRows[3][0] + frame.vpRows[0][0], frame.vpRows[3][1] + frame.vpRows[0][1], frame.vpRows[3][2] + frame.vpRows[0][2], frame.vpRows[3][3] + frame.vpRows[0][3] };
	const float pR[4] = { frame.vpRows[3][0] - frame.vpRows[0][0], frame.vpRows[3][1] - frame.vpRows[0][1], frame.vpRows[3][2] - frame.vpRows[0][2], frame.vpRows[3][3] - frame.vpRows[0][3] };
	const float pB[4] = { frame.vpRows[3][0] + frame.vpRows[1][0], frame.vpRows[3][1] + frame.vpRows[1][1], frame.vpRows[3][2] + frame.vpRows[1][2], frame.vpRows[3][3] + frame.vpRows[1][3] };
	const float pT[4] = { frame.vpRows[3][0] - frame.vpRows[1][0], frame.vpRows[3][1] - frame.vpRows[1][1], frame.vpRows[3][2] - frame.vpRows[1][2], frame.vpRows[3][3] - frame.vpRows[1][3] };
	const float pZ0[4] = { frame.vpRows[2][0], frame.vpRows[2][1], frame.vpRows[2][2], frame.vpRows[2][3] };
	const float pZ1[4] = { frame.vpRows[3][0] - frame.vpRows[2][0], frame.vpRows[3][1] - frame.vpRows[2][1], frame.vpRows[3][2] - frame.vpRows[2][2], frame.vpRows[3][3] - frame.vpRows[2][3] };
	NormalizePlane(pL, frame.frustumPlanes[0]);
	NormalizePlane(pR, frame.frustumPlanes[1]);
	NormalizePlane(pB, frame.frustumPlanes[2]);
	NormalizePlane(pT, frame.frustumPlanes[3]);
	NormalizePlane(reversed ? pZ1 : pZ0, frame.frustumPlanes[4]); // near
	NormalizePlane(reversed ? pZ0 : pZ1, frame.frustumPlanes[5]); // far

	// Prev-frame Hi-Z reprojection (mirrors GpuGrass.cpp:610-620)
	Occlusion::GpuHizInfo prevHiz = {};
	Occlusion::GetPrevGpuHiz(sCamOrigin, prevHiz);
	if (prevHiz.active) {
		const auto& pv = prevHiz.prevView;
		const float w0 = (float)prevHiz.lvl[0].w, h0 = (float)prevHiz.lvl[0].h;
		const float effW = (prevHiz.rectW > 0u) ? ((float)prevHiz.rectW * 0.125f) : w0;
		const float effH = (prevHiz.rectH > 0u) ? ((float)prevHiz.rectH * 0.125f) : h0;
		const float fu = effW / (pv.r - pv.l), fv = effH / (pv.t - pv.b);
		frame.hizOrigin[0] = prevHiz.camDelta[0]; frame.hizOrigin[1] = prevHiz.camDelta[1]; frame.hizOrigin[2] = prevHiz.camDelta[2]; frame.hizOrigin[3] = 1.0f;
		frame.hizSide[0]   = pv.side[0] * fu; frame.hizSide[1] = pv.side[1] * fu; frame.hizSide[2] = pv.side[2] * fu; frame.hizSide[3] = -pv.l * fu;
		frame.hizUp[0]     = pv.up[0] * (-fv); frame.hizUp[1] = pv.up[1] * (-fv); frame.hizUp[2] = pv.up[2] * (-fv); frame.hizUp[3] = pv.t * fv;
		frame.hizFwd[0]    = pv.fwd[0]; frame.hizFwd[1] = pv.fwd[1]; frame.hizFwd[2] = pv.fwd[2]; frame.hizFwd[3] = pv.n;
		frame.hizDim[0]    = w0; frame.hizDim[1] = h0;
		for (UINT k = 0; k < kHizLevels; k++) {
			frame.prevHizLvl[k][0] = prevHiz.lvl[k].off;
			frame.prevHizLvl[k][1] = prevHiz.lvl[k].w;
			frame.prevHizLvl[k][2] = prevHiz.lvl[k].h;
		}
	} else {
		frame.hizFwd[3] = cam->Frustum.Near;
	}

	Occlusion::MipLayout curLvl[kHizLevels] = {};
	UINT midElems = 0;
	ComputePyramid(activeW, activeH, curLvl, midElems);
	if (!EnsureMidHizCapacity(midElems)) { Active = false; sClaimedPasses.Clear(); return; }

	frame.hizDim[2] = (float)curLvl[0].w;
	frame.hizDim[3] = (float)curLvl[0].h;
	for (UINT k = 0; k < kHizLevels; k++) {
		frame.curHizLvl[k][0] = curLvl[k].off;
		frame.curHizLvl[k][1] = curLvl[k].w;
		frame.curHizLvl[k][2] = curLvl[k].h;
	}

	// Lighting, ambient, sky SH, and fog constants
	const PBRShaders* pbr = TheShaderManager->Shaders.PBR;
	const SkyShaders* sky = TheShaderManager->Shaders.Sky;
	const float gamma = (std::max)(LinearScene::Gamma, 1.0f);
	const float invGamma = 1.0f / gamma;

	if (pbr) {
		// PBRShaders::IblAmbient is pre-linearized with 2.2 even when LinearLighting is off; decode when shader skips linearization.
		if (gamma > 1.001f) {
			frame.ambientColor[0] = PBRShaders::IblAmbient.x;
			frame.ambientColor[1] = PBRShaders::IblAmbient.y;
			frame.ambientColor[2] = PBRShaders::IblAmbient.z;
		} else {
			constexpr float kInv22 = 1.0f / 2.2f;
			frame.ambientColor[0] = powf((std::max)(PBRShaders::IblAmbient.x, 0.0f), kInv22);
			frame.ambientColor[1] = powf((std::max)(PBRShaders::IblAmbient.y, 0.0f), kInv22);
			frame.ambientColor[2] = powf((std::max)(PBRShaders::IblAmbient.z, 0.0f), kInv22);
		}
	} else {
		const D3DXVECTOR4& sunAmb = TheShaderManager->ShaderConst.sunAmbient;
		frame.ambientColor[0] = (gamma > 1.0f) ? powf((std::max)(sunAmb.x, 0.0f), gamma) : sunAmb.x;
		frame.ambientColor[1] = (gamma > 1.0f) ? powf((std::max)(sunAmb.y, 0.0f), gamma) : sunAmb.y;
		frame.ambientColor[2] = (gamma > 1.0f) ? powf((std::max)(sunAmb.z, 0.0f), gamma) : sunAmb.z;
	}
	frame.ambientColor[3] = gamma;

	float fogCols[4] = {};
	const bool fogOn = DeferredFog::Params(fogCols);
	const D3DXVECTOR4& fogDist = TheShaderManager->ShaderConst.fogData;
	frame.fogColor[0] = fogCols[0]; frame.fogColor[1] = fogCols[1]; frame.fogColor[2] = fogCols[2];
	frame.fogColor[3] = fogOn ? 1.0f : 0.0f;
	frame.fogParams[0] = fogDist.x;
	frame.fogParams[1] = 1.0f / (std::max)(fogDist.y - fogDist.x, 1.0e-3f);
	frame.fogParams[2] = (std::max)(fogDist.w, 1.0e-4f);
	frame.fogParams[3] = invGamma;

	if (sky) {
		for (int i = 0; i < 9; i++) {
			frame.skySH[i][0] = sky->Constants.IrradianceObjects[i].x;
			frame.skySH[i][1] = sky->Constants.IrradianceObjects[i].y;
			frame.skySH[i][2] = sky->Constants.IrradianceObjects[i].z;
			frame.skySH[i][3] = sky->Constants.IrradianceObjects[i].w;
		}
	}

	const D3DXVECTOR4& sd = TheShaderManager->ShaderConst.SunDir;
	frame.sunDir[0] = sd.x; frame.sunDir[1] = sd.y; frame.sunDir[2] = sd.z;
	frame.sunDir[3] = pbr ? pbr->Constants.LinearScales.z : 1.0f;

	const UINT instCount = (UINT)sInstances.size();
	frame.misc[0] = (float)instCount;
	frame.misc[1] = (float)DebugMode;
	frame.misc[2] = LinearScene::Linear ? 1.0f : 0.0f;
	frame.misc[3] = DeferredRenderer::SheenCompiled() ? DeferredRenderer::SheenFloor : 0.0f;

	frame.misc2[0] = 1.0f;
	frame.misc2[1] = pbr && pbr->Constants.Data.y > 0.0f ? pbr->Constants.Data.y : 1.0f;
	const float prevHizFlag = frame.hizOrigin[3];
	const bool canTwoPassBase = TwoPass && reversed && prevHiz.active && TheTextureManager && TheTextureManager->DepthTexture && sHizBasePipe && sHizMipPipe;
	const bool runTwoPass = hasNear && canTwoPassBase && (instCount >= 32u);
	const bool runRing0TwoPass = hasRing0 && canTwoPassBase && (sRing0RejectedBuf != nullptr);
	sRing0HizActive = runRing0TwoPass ? 1u : 0u;
	if (!runTwoPass) frame.hizOrigin[3] = 0.0f;
	frame.misc2[2] = runTwoPass ? 1.0f : 0.0f;
	frame.misc2[3] = (float)kMaxInstances;

	frame.viewport[0] = (float)activeW;
	frame.viewport[1] = (float)activeH;
	frame.viewport[2] = (float)d0.Width;
	frame.viewport[3] = (float)d0.Height;

	frame.pbrEnv[0] = pbr ? pbr->Constants.LinearScales.w : 0.0f;
	frame.pbrEnv[1] = pbr ? pbr->Constants.MetalLook.x    : 0.55f;
	frame.pbrEnv[2] = pbr ? pbr->Constants.MetalLook.y    : 0.18f;
	frame.pbrEnv[3] = pbr ? pbr->Constants.Metal.x        : 0.0f;
	frame.pbrMetal[0] = pbr ? pbr->Constants.Metal.x      : 0.0f;
	frame.pbrMetal[1] = pbr ? pbr->Constants.Metal.y      : 0.0f;
	frame.pbrMetal[2] = pbr ? pbr->Constants.Metal.z      : 0.15f;
	frame.pbrMetal[3] = pbr ? pbr->Constants.Metal.w      : 0.35f;
	frame.legacyEnvParams[0] = pbr ? pbr->Constants.Env.x : 1.0f;
	frame.legacyEnvParams[1] = pbr ? pbr->Constants.Env.y : 1.0f;
	frame.legacyEnvParams[2] = pbr ? pbr->Constants.Env.z : 1.0f;
	frame.legacyEnvParams[3] = pbr ? (1.0f + pbr->Constants.Env.w) : 1.0f;
	const SkinShaders* skinConst = TheShaderManager ? TheShaderManager->Shaders.Skin : nullptr;
	frame.skinMaterial[0] = skinConst ? skinConst->Constants.Material.x : 1.0f;
	frame.skinMaterial[1] = skinConst ? skinConst->Constants.Material.y : 0.45f;
	frame.skinMaterial[2] = skinConst ? skinConst->Constants.Material.z : 1.0f;
	frame.skinMaterial[3] = skinConst ? skinConst->Constants.Material.w : 0.5f;
	frame.skinLook[0]     = skinConst ? skinConst->Constants.Look.x : 1.0f;
	frame.skinLook[1]     = skinConst ? skinConst->Constants.Look.y : 0.0f;
	frame.skinLook[2]     = skinConst ? skinConst->Constants.Look.z : 0.5f;
	frame.skinLook[3]     = skinConst ? skinConst->Constants.Look.w : 0.0f;
	frame.skinColor[0]    = skinConst ? skinConst->Constants.Color.x : 1.0f;
	frame.skinColor[1]    = skinConst ? skinConst->Constants.Color.y : 0.0f;
	frame.skinColor[2]    = 0.0f;
	frame.skinColor[3]    = skinConst ? (skinConst->Active() ? 1.0f : 0.0f) : 0.0f;

	const TAAEffect* taa = TheShaderManager ? TheShaderManager->Effects.TAA : nullptr;
	const float mipBias = taa ? (std::clamp)(taa->WorldMipBias(), -3.0f, 0.0f) : 0.0f;
	frame.alphaHash[0] = AlphaHash::Constant.x;
	frame.alphaHash[1] = AlphaHash::Constant.y;
	frame.alphaHash[2] = AlphaHash::Constant.z;
	frame.alphaHash[3] = AlphaHash::Constant.w;
	static const ULONGLONG sWaterT0 = GetTickCount64();
	const WaterShaders* water = TheShaderManager ? TheShaderManager->Shaders.Water : nullptr;
	frame.texParams[0] = mipBias;
	frame.texParams[1] = AlphaHash::Live ? 1.0f : 0.0f;
	frame.texParams[2] = (float)(GetTickCount64() - sWaterT0) * 0.001f;
	frame.texParams[3] = water ? water->Constants.Default.waveParams.w : 1.0f;

	const TerrainShaders* ter = TheShaderManager->Shaders.Terrain;
	auto linScale = [gamma](float s) -> float {
		return (gamma > 1.0f) ? powf((std::max)(s, 0.0f), gamma) : s;
	};
	if (sky) {
		for (int i = 0; i < 9; i++) {
			frame.terrainSkySH[i][0] = sky->Constants.IrradianceTerrain[i].x;
			frame.terrainSkySH[i][1] = sky->Constants.IrradianceTerrain[i].y;
			frame.terrainSkySH[i][2] = sky->Constants.IrradianceTerrain[i].z;
			frame.terrainSkySH[i][3] = sky->Constants.IrradianceTerrain[i].w;
		}
	}
	if (ter) {
		frame.terrainData[0] = linScale(ter->Constants.Data.w);    // AmbientScale
		frame.terrainData[1] = ter->Constants.Data.y;              // RoughnessScale
		frame.terrainData[2] = linScale(ter->Constants.SkyData.x); // SkylightingScale
		frame.terrainData[3] = ter->Constants.ExtraData.y;         // TerrainSaturation
		frame.terrainMacro[0] = sTerrainMacroOn ? ter->Constants.MacroData.x : 0.0f;
		frame.terrainMacro[1] = ter->Constants.MacroData.y;
		frame.terrainMacro[2] = ter->Constants.MacroData.z;
		frame.terrainMacro[3] = ter->Constants.MacroData.w;
	} else {
		frame.terrainData[0] = 1.0f; frame.terrainData[1] = 1.0f;
		frame.terrainData[2] = 0.0f; frame.terrainData[3] = 1.0f;
	}
	{
		const D3DXVECTOR4& sunAmb = TheShaderManager->ShaderConst.sunAmbient;
		frame.terrainAmbient[0] = (gamma > 1.0f) ? powf((std::max)(sunAmb.x, 0.0f), gamma) : sunAmb.x;
		frame.terrainAmbient[1] = (gamma > 1.0f) ? powf((std::max)(sunAmb.y, 0.0f), gamma) : sunAmb.y;
		frame.terrainAmbient[2] = (gamma > 1.0f) ? powf((std::max)(sunAmb.z, 0.0f), gamma) : sunAmb.z;
		frame.terrainAmbient[3] = reversed ? 1.0f : 0.0f;
	}
	frame.camWorldPos[0] = (float)sCamOrigin[0];
	frame.camWorldPos[1] = (float)sCamOrigin[1];
	frame.camWorldPos[2] = (float)sCamOrigin[2];
	frame.camWorldPos[3] = 0.0f;

	const float ditherOff = (taa && taa->IsJitterActive())
		? (5.588238f * (float)(TheFrameRateManager ? (TheFrameRateManager->FrameNumber % 64u) : (AlphaHash::Frame % 64u)))
		: 0.0f;
	OuterRingLod::GetActiveLodClipParams(ditherOff, frame.outerObjClip);
	frame.outerObjClip[2] = ditherOff;
	OuterRingLod::GetActiveTerrainClipParams(ditherOff, frame.outerTerClip);
	frame.outerTerClip[2] = ditherOff;
	const float liveGrassStart = (sIniGrassStart && sIniGrassStart->fValue > 100.0f) ? sIniGrassStart->fValue : ((sGrassFadeStart > 100.0f) ? sGrassFadeStart : 7000.0f);
	const float liveGrassRange = (sIniGrassRange && sIniGrassRange->fValue > 100.0f) ? sIniGrassRange->fValue : ((sGrassFadeRange > 100.0f) ? sGrassFadeRange : 1500.0f);
	OuterRingLod::GetOuterGrassFade(liveGrassStart, liveGrassRange, frame.outerGrassFade);

	const bool vbOn = sVanillaBridgeOn;
	const float vbDielectricMax = sVanillaBridgeDielMax;
	const float vbRaw = (vbOn && pbr) ? pbr->Constants.Data.x : 0.0f;
	const bool vbOverMaps = vbRaw > 1.5f;
	frame.vanillaBridge[0] = vbOn ? std::clamp(vbOverMaps ? (vbRaw - 2.0f) : vbRaw, 0.0f, 1.0f) : 0.0f;
	frame.vanillaBridge[1] = vbOverMaps ? 1.0f : 0.0f;
	frame.vanillaBridge[2] = vbDielectricMax;
	frame.vanillaBridge[3] = (DeferredWetness::CompiledIn() && DeferredWetness::WetNow()) ? 1.0f : 0.0f;

	if (pbr) {
		frame.dustData[0] = pbr->DustData.x; frame.dustData[1] = pbr->DustData.y;
		frame.dustData[2] = pbr->DustData.z; frame.dustData[3] = pbr->DustData.w;
		frame.dustColor[0] = pbr->DustColor.x; frame.dustColor[1] = pbr->DustColor.y;
		frame.dustColor[2] = pbr->DustColor.z; frame.dustColor[3] = pbr->DustColor.w;
		frame.dustOrigin[0] = pbr->DustOrigin.x; frame.dustOrigin[1] = pbr->DustOrigin.y;
		frame.dustOrigin[2] = pbr->DustOrigin.z; frame.dustOrigin[3] = pbr->DustOrigin.w;
		frame.microShadow[0] = pbr->MicroShadow.x; frame.microShadow[1] = pbr->MicroShadow.y;
		frame.microShadow[2] = pbr->MicroShadow.z; frame.microShadow[3] = pbr->MicroShadow.w;
	}
	if (ter && sTerrainVarOn) {
		frame.terrainVarData[0] = ter->Constants.VariationData.x;
		frame.terrainVarData[1] = ter->Constants.VariationData.y;
		frame.terrainVarData[2] = ter->Constants.VariationData.z;
		frame.terrainVarData[3] = ter->Constants.VariationData.w;
		frame.terrainVarExtra[0] = ter->Constants.VariationExtra.x;
	}
	const POMShaders* pom = TheShaderManager ? TheShaderManager->Shaders.POM : nullptr;
	if (pom) {
		frame.parallaxData[0] = pom->Constants.Data.x;
		frame.parallaxData[1] = pom->Constants.Data.y;
		frame.parallaxData[2] = pom->Constants.Data.z;
		frame.parallaxData[3] = pom->Constants.Data.w;
	}

	ID3D9NvrExt* ext = DxvkCompute::Extension();
	const UInt32 zeros[kStatsBytes / 4] = {};
	ID3D9NvrExtBuffer* prevHizBuf = (prevHiz.active && prevHiz.buf) ? prevHiz.buf : sDummyHizBuf;
	const NVR_EXT_RESOURCE_BINDING cullBindings[] = {
		{ 0, NVR_EXT_BIND_STORAGE_BUFFER, sFrameBuf,    0, 0, 0, FALSE },
		{ 1, NVR_EXT_BIND_STORAGE_BUFFER, sInstanceBuf, 0, 0, 0, FALSE },
		{ 2, NVR_EXT_BIND_STORAGE_BUFFER, prevHizBuf,   0, 0, 0, FALSE },
		{ 3, NVR_EXT_BIND_STORAGE_BUFFER, sMidHizBuf,   0, 0, 0, FALSE },
		{ 4, NVR_EXT_BIND_STORAGE_BUFFER, sIndirectBuf, 0, 0, 0, FALSE },
		{ 5, NVR_EXT_BIND_STORAGE_BUFFER, sCountBuf,    0, 0, 0, FALSE },
		{ 6, NVR_EXT_BIND_STORAGE_BUFFER, sRejectedBuf, 0, 0, 0, FALSE },
	};

	// Common graphics draw setup
	NVR_EXT_DEPTH_STENCIL dsDesc = {};
	dsDesc.pResource        = ds.ptr;
	dsDesc.DepthTest        = TRUE;
	dsDesc.DepthWrite       = TRUE;
	dsDesc.DepthCompare     = reversed ? NVR_EXT_COMPARE_GREATER_EQUAL : NVR_EXT_COMPARE_LESS_EQUAL;
	dsDesc.StencilReadMask  = 0xFFu;
	dsDesc.StencilWriteMask = 0xFFu;

	NVR_EXT_BINDLESS_DRAW_DESC drawDesc = {};
	drawDesc.pPipeline          = sDrawPipe;
	drawDesc.TargetCount        = 4u;
	drawDesc.Targets[0]         = { rt0.ptr, 0, 0, FALSE };
	drawDesc.Targets[1]         = { rt1,     0, 0, FALSE };
	drawDesc.Targets[2]         = { rt2,     0, 0, FALSE };
	drawDesc.Targets[3]         = { rt3,     0, 0, FALSE };
	drawDesc.pDepthStencil      = &dsDesc;
	drawDesc.ViewportX          = (INT)activeX;
	drawDesc.ViewportY          = (INT)activeY;
	drawDesc.ViewportWidth      = activeW;
	drawDesc.ViewportHeight     = activeH;
	drawDesc.Multisample        = (d0.MultiSampleType != D3DMULTISAMPLE_NONE) ? TRUE : FALSE;
	drawDesc.StorageBufferCount = 5u;
	drawDesc.pStorageBuffers[0] = sFrameBuf;
	drawDesc.pStorageBuffers[1] = sInstanceBuf;
	drawDesc.pStorageBuffers[2] = sVertexBuf;
	drawDesc.pStorageBuffers[3] = sBoneBuf;
	drawDesc.pStorageBuffers[4] = sMaterialBuf;
	drawDesc.pIndexBuffer       = sIndexBuf;
	drawDesc.pIndirectArgs      = sIndirectBuf;
	drawDesc.IndirectStride     = sizeof(DrawIndexedIndirectCmd);
	drawDesc.pCountBuffer       = sCountBuf;
	drawDesc.MaxDrawCount       = kMaxInstances;

	auto emitPassDraws = [&](ID3D9NvrExtBindlessPipeline* pipe, UINT rBack, UINT cBack, UINT nBack, UINT rTwo, UINT cTwo, UINT nTwo, bool* anyOkOut = nullptr) {
		drawDesc.pPipeline = pipe;
		auto logDrawErr = [](HRESULT hr) {
			if (FAILED(hr)) {
				static bool sWarnedWorldDraw = false;
				if (!sWarnedWorldDraw) {
					sWarnedWorldDraw = true;
					Logger::Log("[WARNING] GpuDrivenWorld: world DrawBindlessIndirectCount failed (hr=0x%08lX)", hr);
				}
			}
		};
		if (nBack > 0u) {
			drawDesc.CullMode       = NVR_EXT_CULL_BACK;
			drawDesc.IndirectOffset = rBack * kMaxInstances * (UINT)sizeof(DrawIndexedIndirectCmd);
			drawDesc.CountOffset    = cBack * 4u;
			drawDesc.MaxDrawCount   = nBack;
			const HRESULT hr = sBindless->DrawBindlessIndirectCount(&drawDesc);
			logDrawErr(hr);
			if (SUCCEEDED(hr) && anyOkOut) *anyOkOut = true;
		}
		if (nTwo > 0u) {
			drawDesc.CullMode       = NVR_EXT_CULL_NONE;
			drawDesc.IndirectOffset = rTwo * kMaxInstances * (UINT)sizeof(DrawIndexedIndirectCmd);
			drawDesc.CountOffset    = cTwo * 4u;
			drawDesc.MaxDrawCount   = nTwo;
			const HRESULT hr = sBindless->DrawBindlessIndirectCount(&drawDesc);
			logDrawErr(hr);
			if (SUCCEEDED(hr) && anyOkOut) *anyOkOut = true;
		}
	};

	if (sOuterMatDirty && !sOuterMatDescs.empty() && sMaterialBuf) {
		if (UploadBufferChunked(ext, sMaterialBuf, 0, sOuterMatDescs.data(), (UINT)(sOuterMatDescs.size() * sizeof(MaterialResolver::GpuMaterialDesc))))
			sOuterMatDirty = false;
	}
	if (!sInnerMatDescs.empty() && sMaterialBuf) {
		UploadBufferChunked(ext, sMaterialBuf, kMaxOuterMaterials * (UINT)sizeof(MaterialResolver::GpuMaterialDesc),
			sInnerMatDescs.data(), (UINT)(sInnerMatDescs.size() * sizeof(MaterialResolver::GpuMaterialDesc)));
	}

	// Tier 3 Step 4 + Phase 4: Draw retained Ring-0 world (2-pass prev-frame + mid-frame Hi-Z when available).
	bool r0DrawnP1 = false;
	UINT r0HighWaterSaved = 0u;
	NVR_EXT_RESOURCE_BINDING r0CullBindingsSaved[7] = {};
	NVR_EXT_BINDLESS_DRAW_DESC r0ddSaved = {};
	uint8_t r0MainMask = 0xFu, r0ShadowMask = 0xFu;
	if (sRing0Active) Ring0World::GetBucketMasks(r0MainMask, r0ShadowMask);
	if (hasRing0 && r0MainMask != 0u) {
		auto flushSlot = [&](uint32_t slotIdx, const Ring0World::RawInstance& raw) -> bool {
			return sRing0InstBuf && SUCCEEDED(ext->UpdateBuffer(sRing0InstBuf, slotIdx * (UINT)sizeof(GpuWorldInstance), (UINT)sizeof(GpuWorldInstance), raw.data));
		};
		Ring0World::FlushDirtySlots(flushSlot);

		LARGE_INTEGER r0t0 = {}, r0t1 = {};
		QueryPerformanceCounter(&r0t0);
		double r0Anchor[3] = {};
		Ring0World::GetAnchor(r0Anchor);
		const UINT r0HighWater = Ring0World::HighWaterSlots();
		r0HighWaterSaved = r0HighWater;
		GpuWorldFrame r0Frame = frame;
		r0Frame.hizOrigin[3]   = runRing0TwoPass ? prevHizFlag : 0.0f;
		r0Frame.misc2[2]       = runRing0TwoPass ? 1.0f : 0.0f;
		r0Frame.misc2[3]       = (float)Ring0World::kMaxRing0Instances;
		r0Frame.camWorldPos[3] = 0.0f; // near-world shading (not outer-ring)
		r0Frame.outerDelta[0]  = (float)(sCamOrigin[0] - r0Anchor[0]);
		r0Frame.outerDelta[1]  = (float)(sCamOrigin[1] - r0Anchor[1]);
		r0Frame.outerDelta[2]  = (float)(sCamOrigin[2] - r0Anchor[2]);
		r0Frame.outerDelta[3]  = 1.0f; // apply anchor delta in GpuWorldCull.comp & GpuWorld.vert
		r0Frame.misc[0]        = (float)r0HighWater;

		const NVR_EXT_RESOURCE_BINDING r0CullBindings[] = {
			{ 0, NVR_EXT_BIND_STORAGE_BUFFER, sRing0FrameBuf,    0, 0, 0, FALSE },
			{ 1, NVR_EXT_BIND_STORAGE_BUFFER, sRing0InstBuf,     0, 0, 0, FALSE },
			{ 2, NVR_EXT_BIND_STORAGE_BUFFER, prevHizBuf,        0, 0, 0, FALSE },
			{ 3, NVR_EXT_BIND_STORAGE_BUFFER, sMidHizBuf,        0, 0, 0, FALSE },
			{ 4, NVR_EXT_BIND_STORAGE_BUFFER, sRing0IndirectBuf, 0, 0, 0, FALSE },
			{ 5, NVR_EXT_BIND_STORAGE_BUFFER, sRing0CountBuf,    0, 0, 0, FALSE },
			{ 6, NVR_EXT_BIND_STORAGE_BUFFER, sRing0RejectedBuf ? sRing0RejectedBuf : sRejectedBuf, 0, 0, 0, FALSE },
		};
		std::memcpy(r0CullBindingsSaved, r0CullBindings, sizeof(r0CullBindings));
		if (UploadBufferChunked(ext, sRing0FrameBuf, 0u, &r0Frame, sizeof(r0Frame)) &&
			UploadBufferChunked(ext, sRing0CountBuf, 0u, zeros, kStatsBytes)) {
			NVR_EXT_DISPATCH_DESC ddr0 = {};
			ddr0.pPipeline    = sCull1Pipe;
			ddr0.BindingCount = _countof(r0CullBindings);
			ddr0.pBindings    = r0CullBindings;
			ddr0.GroupsX      = (r0HighWater + 63u) / 64u;
			ddr0.GroupsY      = 1u;
			ddr0.GroupsZ      = 1u;
			if (SUCCEEDED(ext->Dispatch(&ddr0))) {
				const UInt32 pushR0[4] = { 1u, 0u, 0u, 0u };
				NVR_EXT_BINDLESS_DRAW_DESC r0dd = drawDesc;
				r0dd.pStorageBuffers[0] = sRing0FrameBuf;
				r0dd.pStorageBuffers[1] = sRing0InstBuf;
				r0dd.pStorageBuffers[2] = sVertexBuf;
				r0dd.pStorageBuffers[3] = sBoneBuf;
				r0dd.pStorageBuffers[4] = sMaterialBuf;
				r0dd.pIndexBuffer       = sIndexBuf;
				r0dd.pIndirectArgs      = sRing0IndirectBuf;
				r0dd.pCountBuffer       = sRing0CountBuf;
				r0dd.pPushData          = pushR0;
				r0dd.PushDataSize       = sizeof(pushR0);
				r0ddSaved = r0dd;
				auto emitR0 = [&](ID3D9NvrExtBindlessPipeline* pipe, UINT rBack, UINT cBack, UINT rTwo, UINT cTwo, UINT bitBase) -> bool {
					r0dd.pPipeline = pipe;
					r0dd.MaxDrawCount = r0HighWater;
					if (r0MainMask & (1u << bitBase)) {
						r0dd.CullMode = NVR_EXT_CULL_BACK;
						r0dd.IndirectOffset = rBack * Ring0World::kMaxRing0Instances * (UINT)sizeof(DrawIndexedIndirectCmd);
						r0dd.CountOffset = cBack * 4u;
						if (FAILED(sBindless->DrawBindlessIndirectCount(&r0dd))) return false;
					}
					if (r0MainMask & (1u << (bitBase + 1u))) {
						r0dd.CullMode = NVR_EXT_CULL_NONE;
						r0dd.IndirectOffset = rTwo * Ring0World::kMaxRing0Instances * (UINT)sizeof(DrawIndexedIndirectCmd);
						r0dd.CountOffset = cTwo * 4u;
						if (FAILED(sBindless->DrawBindlessIndirectCount(&r0dd))) return false;
					}
					return true;
				};
				if (!emitR0(sDrawOpaquePipe, 0u, 0u, 1u, 1u, 0u) || !emitR0(sDrawPipe, 4u, 8u, 5u, 9u, 2u)) {
					unclaimWorld();
					return;
				}
				r0DrawnP1 = true;
			} else {
				unclaimWorld();
				return;
			}
		} else {
			unclaimWorld();
			return;
		}
		QueryPerformanceCounter(&r0t1);
		const float r0Ms = sQpcInvMs > 0.0 ? (float)((double)(r0t1.QuadPart - r0t0.QuadPart) * sQpcInvMs) : 0.0f;
		Stats.ring0Ms = r0Ms;
		sRing0MsSum += r0Ms;
	}

	if (hasNear || hasRing0 || hasOuter) {
		sLastWorldFrame = frame;
	}
	bool nearPayloadQueued = false;
	UINT nearOpBack = 0u, nearOpTwo = 0u, nearAlBack = 0u, nearAlTwo = 0u;
	GpuWorldFrame nearFrameCopy = {};
	if (hasNear) {
		nearFrameCopy = frame;
		sLastWorldFrame = frame;
		sBlendFrameValid = true;
		if (!UploadBufferChunked(ext, sFrameBuf, 0, &frame, sizeof(frame)) ||
			!UploadBufferChunked(ext, sInstanceBuf, 0, sInstances.data(), instCount * sizeof(GpuWorldInstance)) ||
			(!sBones.empty() && !UploadBufferChunked(ext, sBoneBuf, 0, sBones.data(), (UINT)(sBones.size() * sizeof(float)))) ||
			!UploadBufferChunked(ext, sCountBuf, 0, zeros, kStatsBytes)) {
			unclaimWorld();
			return;
		}

		// Pass 1 cull
		{
			NVR_EXT_DISPATCH_DESC dd = {};
			dd.pPipeline    = sCull1Pipe;
			dd.BindingCount = _countof(cullBindings);
			dd.pBindings    = cullBindings;
			dd.GroupsX      = (instCount + 63u) / 64u;
			dd.GroupsY      = 1u;
			dd.GroupsZ      = 1u;
			if (FAILED(ext->Dispatch(&dd))) {
				unclaimWorld();
				return;
			}
		}

		UINT opBackCount = 0u, opTwoCount = 0u, alBackCount = 0u, alTwoCount = 0u;
		for (const GpuWorldInstance& inst : sInstances) {
			const bool twoSided     = (inst.geom[3] & kFlagTwoSided) != 0u;
			const bool needsDiscard = ((inst.geom[3] & kFlagAlphaTest) != 0u) || (fabsf(inst.bmax[3]) < 0.999f);
			if (needsDiscard) {
				if (twoSided) alTwoCount++; else alBackCount++;
			} else {
				if (twoSided) opTwoCount++; else opBackCount++;
			}
		}
		nearOpBack = opBackCount; nearOpTwo = opTwoCount; nearAlBack = alBackCount; nearAlTwo = alTwoCount;

		// Pass 1 draw (opaque Early-Z before alpha-tested cutouts)
		const UInt32 push1[4] = { 1u, 0u, 0u, 0u };
		drawDesc.pPushData    = push1;
		drawDesc.PushDataSize = sizeof(push1);
		bool nearAnyDrawn = false;
		emitPassDraws(sDrawOpaquePipe, 0u, 0u, opBackCount, 1u, 1u, opTwoCount, &nearAnyDrawn);
		emitPassDraws(sDrawPipe,       4u, 8u, alBackCount, 5u, 9u, alTwoCount, &nearAnyDrawn);
		if (!nearAnyDrawn && (opBackCount + opTwoCount + alBackCount + alTwoCount) > 0u) {
			unclaimWorld();
			if (!hasOuter) return;
		} else {
			nearPayloadQueued = (d0.MultiSampleType == D3DMULTISAMPLE_NONE);
			sWorldDrawnThisFrame = true;
			sWorldVpX = activeX; sWorldVpY = activeY; sWorldVpW = activeW; sWorldVpH = activeH;
			sWorldMsaa = (d0.MultiSampleType != D3DMULTISAMPLE_NONE);
			sLastWorldMsaa = sWorldMsaa;
			sWorldInstCount = instCount;
		}

		// Pass 2: resolve current depth -> build mid-frame Hi-Z -> recover disoccluded -> draw
		if (runTwoPass) {
			IDirect3DTexture9* depthTex = TheTextureManager->DepthTexture;
			TheRenderManager->ResolveDepthBuffer(depthTex);

			struct HizBasePush { UInt32 size[4]; UInt32 origin[4]; };
			static_assert(sizeof(HizBasePush) == 32, "GpuWorldHizBuild.comp HizBasePush");
			const HizBasePush hizBasePush = {
				{ activeW, activeH, curLvl[0].w, curLvl[0].h },
				{ activeX, activeY, 0u, 0u }
			};
			const NVR_EXT_RESOURCE_BINDING hb[] = {
				{ 0, NVR_EXT_BIND_SAMPLED_IMAGE,  depthTex,   0, 0, 0, FALSE },
				{ 0, NVR_EXT_BIND_STORAGE_BUFFER, sMidHizBuf, 0, 0, 0, FALSE },
			};
			NVR_EXT_DISPATCH_DESC dBase = {};
			dBase.pPipeline    = sHizBasePipe;
			dBase.BindingCount = _countof(hb);
			dBase.pBindings    = hb;
			dBase.pPushData    = &hizBasePush;
			dBase.PushDataSize = sizeof(hizBasePush);
			dBase.GroupsX      = curLvl[0].w;
			dBase.GroupsY      = curLvl[0].h;
			dBase.GroupsZ      = 1u;
			ext->Dispatch(&dBase);

			const NVR_EXT_RESOURCE_BINDING hm[] = {
				{ 0, NVR_EXT_BIND_STORAGE_BUFFER, sMidHizBuf, 0, 0, 0, FALSE },
			};
			for (UINT L = 1u; L < kHizLevels; L++) {
				const UInt32 mipPush[8] = {
					curLvl[L - 1u].off, curLvl[L - 1u].w, curLvl[L - 1u].h, 0u,
					curLvl[L].off,      curLvl[L].w,      curLvl[L].h,      0u
				};
				NVR_EXT_DISPATCH_DESC dMip = {};
				dMip.pPipeline    = sHizMipPipe;
				dMip.BindingCount = _countof(hm);
				dMip.pBindings    = hm;
				dMip.pPushData    = mipPush;
				dMip.PushDataSize = sizeof(mipPush);
				dMip.GroupsX      = (curLvl[L].w + 7u) / 8u;
				dMip.GroupsY      = (curLvl[L].h + 7u) / 8u;
				dMip.GroupsZ      = 1u;
				ext->Dispatch(&dMip);
			}

			// Pass 2 cull
			{
				NVR_EXT_DISPATCH_DESC dd2 = {};
				dd2.pPipeline    = sCull2Pipe;
				dd2.BindingCount = _countof(cullBindings);
				dd2.pBindings    = cullBindings;
				dd2.GroupsX      = (instCount + 63u) / 64u;
				dd2.GroupsY      = 1u;
				dd2.GroupsZ      = 1u;
				ext->Dispatch(&dd2);
			}

			// Pass 2 draw (opaque Early-Z before alpha-tested cutouts)
			const UInt32 push2[4] = { 2u, 0u, 0u, 0u };
			drawDesc.pPushData    = push2;
			drawDesc.PushDataSize = sizeof(push2);
			emitPassDraws(sDrawOpaquePipe, 2u, 3u,  opBackCount, 3u, 4u,  opTwoCount);
			emitPassDraws(sDrawPipe,       6u, 10u, alBackCount, 7u, 11u, alTwoCount);
		}

		// Queue non-blocking async readback of GPU cull counters before outer ring reuses sCountBuf
		if (sReadback) {
			PollReadback();
			const int slot = (int)(sFrameCounter & 3u);
			if (sStatsRb[slot]) {
				if (SUCCEEDED(sReadback->CopyToReadback(sStatsRb[slot], 0, sCountBuf, 0, kStatsBytes)))
					sRbPending[slot] = true;
			}
			sFrameCounter++;
		}
	}

	// Shared mid-frame Hi-Z recovery for Ring-0 when hasNear is false (otherwise built inside hasNear above)
	if (r0DrawnP1 && runRing0TwoPass && !(hasNear && runTwoPass)) {
		IDirect3DTexture9* depthTex = TheTextureManager->DepthTexture;
		TheRenderManager->ResolveDepthBuffer(depthTex);

		struct HizBasePush { UInt32 size[4]; UInt32 origin[4]; };
		const HizBasePush hizBasePush = {
			{ activeW, activeH, curLvl[0].w, curLvl[0].h },
			{ activeX, activeY, 0u, 0u }
		};
		const NVR_EXT_RESOURCE_BINDING hb[] = {
			{ 0, NVR_EXT_BIND_SAMPLED_IMAGE,  depthTex,   0, 0, 0, FALSE },
			{ 0, NVR_EXT_BIND_STORAGE_BUFFER, sMidHizBuf, 0, 0, 0, FALSE },
		};
		NVR_EXT_DISPATCH_DESC dBase = {};
		dBase.pPipeline    = sHizBasePipe;
		dBase.BindingCount = _countof(hb);
		dBase.pBindings    = hb;
		dBase.pPushData    = &hizBasePush;
		dBase.PushDataSize = sizeof(hizBasePush);
		dBase.GroupsX      = curLvl[0].w;
		dBase.GroupsY      = curLvl[0].h;
		dBase.GroupsZ      = 1u;
		ext->Dispatch(&dBase);

		const NVR_EXT_RESOURCE_BINDING hm[] = {
			{ 0, NVR_EXT_BIND_STORAGE_BUFFER, sMidHizBuf, 0, 0, 0, FALSE },
		};
		for (UINT L = 1u; L < kHizLevels; L++) {
			const UInt32 mipPush[8] = {
				curLvl[L - 1u].off, curLvl[L - 1u].w, curLvl[L - 1u].h, 0u,
				curLvl[L].off,      curLvl[L].w,      curLvl[L].h,      0u
			};
			NVR_EXT_DISPATCH_DESC dMip = {};
			dMip.pPipeline    = sHizMipPipe;
			dMip.BindingCount = _countof(hm);
			dMip.pBindings    = hm;
			dMip.pPushData    = mipPush;
			dMip.PushDataSize = sizeof(mipPush);
			dMip.GroupsX      = (curLvl[L].w + 7u) / 8u;
			dMip.GroupsY      = (curLvl[L].h + 7u) / 8u;
			dMip.GroupsZ      = 1u;
			ext->Dispatch(&dMip);
		}
	}
	if (r0DrawnP1 && runRing0TwoPass) {
		NVR_EXT_DISPATCH_DESC dd2r0 = {};
		dd2r0.pPipeline    = sCull2Pipe;
		dd2r0.BindingCount = _countof(r0CullBindingsSaved);
		dd2r0.pBindings    = r0CullBindingsSaved;
		dd2r0.GroupsX      = (r0HighWaterSaved + 63u) / 64u;
		dd2r0.GroupsY      = 1u;
		dd2r0.GroupsZ      = 1u;
		if (SUCCEEDED(ext->Dispatch(&dd2r0))) {
			const UInt32 pushR02[4] = { 2u, 0u, 0u, 0u };
			NVR_EXT_BINDLESS_DRAW_DESC r0dd2 = r0ddSaved;
			r0dd2.pPushData    = pushR02;
			r0dd2.PushDataSize = sizeof(pushR02);
			auto emitR02 = [&](ID3D9NvrExtBindlessPipeline* pipe, UINT rBack, UINT cBack, UINT rTwo, UINT cTwo, UINT bitBase) {
				r0dd2.pPipeline = pipe;
				r0dd2.MaxDrawCount = r0HighWaterSaved;
				if (r0MainMask & (1u << bitBase)) {
					r0dd2.CullMode = NVR_EXT_CULL_BACK;
					r0dd2.IndirectOffset = rBack * Ring0World::kMaxRing0Instances * (UINT)sizeof(DrawIndexedIndirectCmd);
					r0dd2.CountOffset = cBack * 4u;
					sBindless->DrawBindlessIndirectCount(&r0dd2);
				}
				if (r0MainMask & (1u << (bitBase + 1u))) {
					r0dd2.CullMode = NVR_EXT_CULL_NONE;
					r0dd2.IndirectOffset = rTwo * Ring0World::kMaxRing0Instances * (UINT)sizeof(DrawIndexedIndirectCmd);
					r0dd2.CountOffset = cTwo * 4u;
					sBindless->DrawBindlessIndirectCount(&r0dd2);
				}
			};
			emitR02(sDrawOpaquePipe, 2u, 3u,  3u, 4u, 0u);
			emitR02(sDrawPipe,       6u, 10u, 7u, 11u, 2u);
		}
	}

	bool outerPayloadQueued = false;
	UINT outerTotalQueued = 0u;
	if (hasOuter) {
		ID3D9NvrExtBuffer* outerVB = OuterRingLod::GetVertexBuffer();
		ID3D9NvrExtBuffer* outerIB = OuterRingLod::GetIndexBuffer();
		if (outerVB && outerIB && sOuterInstBuf && sOuterDrawPipe && sOuterDrawOpaquePipe) {
			double outerAnchor[3] = {};
			uint32_t outerTotal = 0u;
			auto uploadOuterSpan = [&](uint32_t firstInst, const GpuWorldInstance* src, uint32_t cnt) -> bool {
				if (!cnt || !src) return true;
				return UploadBufferChunked(ext, sOuterInstBuf,
					firstInst * (UINT)sizeof(GpuWorldInstance), src, cnt * (UINT)sizeof(GpuWorldInstance));
			};
			if (OuterRingLod::SyncPersistentInstances<GpuWorldInstance>(sCamOrigin, kMaxOuterInstances, outerAnchor, outerTotal, uploadOuterSpan, AllocOuterMaterial) && outerTotal > 0u) {
				if (sOuterMatDirty && !sOuterMatDescs.empty() && sMaterialBuf) {
					if (UploadBufferChunked(ext, sMaterialBuf, 0, sOuterMatDescs.data(), (UINT)(sOuterMatDescs.size() * sizeof(MaterialResolver::GpuMaterialDesc))))
						sOuterMatDirty = false;
				}
				frame.hizOrigin[3]   = 0.0f;
				frame.misc2[2]       = 0.0f;
				frame.camWorldPos[3] = 1.0f;
				frame.misc[0]        = (float)outerTotal;
				frame.outerDelta[0]  = (float)(sCamOrigin[0] - outerAnchor[0]);
				frame.outerDelta[1]  = (float)(sCamOrigin[1] - outerAnchor[1]);
				frame.outerDelta[2]  = (float)(sCamOrigin[2] - outerAnchor[2]);
				frame.outerDelta[3]  = 0.0f;

				ID3D9NvrExtBuffer* const outerFrm = sOuterFrameBuf ? sOuterFrameBuf : sFrameBuf;
				ID3D9NvrExtBuffer* const outerInd = sOuterIndirectBuf ? sOuterIndirectBuf : sIndirectBuf;
				ID3D9NvrExtBuffer* const outerCnt = sOuterCountBuf ? sOuterCountBuf : sCountBuf;
				const NVR_EXT_RESOURCE_BINDING outerCullBindings[] = {
					{ 0, NVR_EXT_BIND_STORAGE_BUFFER, outerFrm,     0, 0, 0, FALSE },
					{ 1, NVR_EXT_BIND_STORAGE_BUFFER, sOuterInstBuf, 0, 0, 0, FALSE },
					{ 2, NVR_EXT_BIND_STORAGE_BUFFER, prevHizBuf,    0, 0, 0, FALSE },
					{ 3, NVR_EXT_BIND_STORAGE_BUFFER, sMidHizBuf,    0, 0, 0, FALSE },
					{ 4, NVR_EXT_BIND_STORAGE_BUFFER, outerInd,      0, 0, 0, FALSE },
					{ 5, NVR_EXT_BIND_STORAGE_BUFFER, outerCnt,      0, 0, 0, FALSE },
					{ 6, NVR_EXT_BIND_STORAGE_BUFFER, sRejectedBuf,  0, 0, 0, FALSE },
				};
				if (UploadBufferChunked(ext, outerFrm, 0, &frame, sizeof(frame)) &&
					UploadBufferChunked(ext, outerCnt, 0, zeros, kStatsBytes)) {
					NVR_EXT_DISPATCH_DESC ddo = {};
					ddo.pPipeline    = sCull1Pipe;
					ddo.BindingCount = _countof(outerCullBindings);
					ddo.pBindings    = outerCullBindings;
					ddo.GroupsX      = (outerTotal + 63u) / 64u;
					ddo.GroupsY      = 1u;
					ddo.GroupsZ      = 1u;
					ext->Dispatch(&ddo);

					const UInt32 pushOuter[4]   = { 1u, 0u, 0u, 0u };
					drawDesc.pStorageBuffers[0] = outerFrm;
					drawDesc.pStorageBuffers[1] = sOuterInstBuf;
					drawDesc.pStorageBuffers[2] = outerVB;
					drawDesc.pIndexBuffer       = outerIB;
					drawDesc.pIndirectArgs      = outerInd;
					drawDesc.pCountBuffer       = outerCnt;
					drawDesc.pPushData          = pushOuter;
					drawDesc.PushDataSize       = sizeof(pushOuter);
					const UINT capDraws = (std::min<UINT>)(outerTotal, kMaxInstances);
					emitPassDraws(sOuterDrawOpaquePipe, 0u, 0u, capDraws, 1u, 1u, capDraws);
					emitPassDraws(sOuterDrawPipe,       4u, 8u, capDraws, 5u, 9u, capDraws);
					if (d0.MultiSampleType == D3DMULTISAMPLE_NONE) {
						outerPayloadQueued = true;
						outerTotalQueued   = outerTotal;
					}
				}
			}
		}
	}

	// Draw GPU-driven SpeedTree leaves into the exact same 4-MRT GBufferV2 + reversed-Z depth buffer
	if (hasLeaves && d0.MultiSampleType == D3DMULTISAMPLE_NONE) {
		static GpuTimer gdwLeafTimer("  GDW: leaf cards");
		GpuProfileScope gdwLeafGpu(gdwLeafTimer, dev);
		LARGE_INTEGER lf0, lf1;
		QueryPerformanceCounter(&lf0);

		const PBRShaders* pbr = TheShaderManager ? TheShaderManager->Shaders.PBR : nullptr;
		const SkyShaders* sky = TheShaderManager ? TheShaderManager->Shaders.Sky : nullptr;
		const SandstormEffect* sandstorm = TheShaderManager ? TheShaderManager->Effects.Sandstorm : nullptr;
		const TAAEffect* taa = TheShaderManager ? TheShaderManager->Effects.TAA : nullptr;

		GpuLeafFrame lf = {};
		std::memcpy(lf.vpRows, frame.vpRows, sizeof(lf.vpRows));
		lf.camWorldPos[0] = (float)sCamOrigin[0];
		lf.camWorldPos[1] = (float)sCamOrigin[1];
		lf.camWorldPos[2] = (float)sCamOrigin[2];
		lf.camWorldPos[3] = LinearScene::Linear ? 1.0f : 0.0f;
		const float gamma = (std::max)(LinearScene::Gamma, 1.0f);
		lf.viewport[0] = (float)activeW;
		lf.viewport[1] = (float)activeH;
		lf.viewport[2] = gamma;
		lf.viewport[3] = 1.0f / gamma;
		const D3DXVECTOR4& sunAmb = TheShaderManager->ShaderConst.sunAmbient;
		const D3DXVECTOR4& sunCol = TheShaderManager->ShaderConst.sunColor;
		lf.ambientColor[0] = sunAmb.x; lf.ambientColor[1] = sunAmb.y; lf.ambientColor[2] = sunAmb.z;
		float fogCols[4] = {};
		const bool fogOn = DeferredFog::Params(fogCols);
		const D3DXVECTOR4& fogDist = TheShaderManager->ShaderConst.fogData;
		lf.ambientColor[3] = fogOn ? 1.0f : 0.0f;
		lf.diffuseColor[0] = sunCol.x; lf.diffuseColor[1] = sunCol.y; lf.diffuseColor[2] = sunCol.z;
		lf.diffuseColor[3] = 1.0f;
		lf.fogColor[0] = fogCols[0]; lf.fogColor[1] = fogCols[1]; lf.fogColor[2] = fogCols[2];
		lf.fogColor[3] = isExterior ? 1.0f : 0.0f;
		lf.fogParams[0] = fogDist.x;
		lf.fogParams[1] = 1.0f / (std::max)(fogDist.y - fogDist.x, 1.0e-3f);
		lf.fogParams[2] = (std::max)(fogDist.w, 1.0e-4f);
		lf.fogParams[3] = taa ? (std::clamp)(taa->WorldMipBias(), -3.0f, 0.0f) : 0.0f;
		const D3DXVECTOR4& sd = TheShaderManager->ShaderConst.SunDir;
		const float sl = sqrtf(sd.x * sd.x + sd.y * sd.y + sd.z * sd.z);
		if (sl > 1.0e-6f) { lf.sunDirWorld[0] = sd.x / sl; lf.sunDirWorld[1] = sd.y / sl; lf.sunDirWorld[2] = sd.z / sl; }
		else { lf.sunDirWorld[0] = 0.0f; lf.sunDirWorld[1] = 0.0f; lf.sunDirWorld[2] = 1.0f; }
		lf.sunDirWorld[3] = 0.5f;
		lf.translucency[0] = pbr ? pbr->Constants.Translucency.x : 0.0f;
		lf.translucency[1] = pbr ? (std::max)(pbr->Constants.Translucency.y, 1.0e-4f) : 1.0f;
		lf.translucency[2] = pbr ? pbr->Constants.Translucency.z : 0.0f;
		lf.translucency[3] = AlphaHash::Live ? 1.0f : 0.0f;
		lf.alphaHash[0] = AlphaHash::Constant.x; lf.alphaHash[1] = AlphaHash::Constant.y;
		lf.alphaHash[2] = AlphaHash::Constant.z; lf.alphaHash[3] = AlphaHash::Constant.w;
		if (sandstorm) {
			lf.leafStorm[0] = sandstorm->Constants.LeafStorm.x;
			lf.leafStorm[1] = sandstorm->Constants.LeafStorm.y;
			lf.leafStorm[2] = sandstorm->Constants.LeafStorm.z;
		} else {
			lf.leafStorm[0] = 1.0f;
		}
		lf.plantWind[0][0] = PlantWind::LeafA.x; lf.plantWind[0][1] = PlantWind::LeafA.y; lf.plantWind[0][2] = PlantWind::LeafA.z; lf.plantWind[0][3] = PlantWind::LeafA.w;
		lf.plantWind[1][0] = PlantWind::LeafB.x; lf.plantWind[1][1] = PlantWind::LeafB.y; lf.plantWind[1][2] = PlantWind::LeafB.z; lf.plantWind[1][3] = PlantWind::LeafB.w;
		lf.plantWind[2][0] = PlantWind::LeafC.x; lf.plantWind[2][1] = PlantWind::LeafC.y; lf.plantWind[2][2] = PlantWind::LeafC.z; lf.plantWind[2][3] = PlantWind::LeafC.w;
		if (Pointers::ShaderParams::RockParams) std::memcpy(lf.rockParams, Pointers::ShaderParams::RockParams, 16u);
		if (Pointers::ShaderParams::RustleParams) std::memcpy(lf.rustleParams, Pointers::ShaderParams::RustleParams, 16u);
		if (Pointers::ShaderParams::WindMatrixes) std::memcpy(lf.windMatrixes, Pointers::ShaderParams::WindMatrixes, 16u * 16u);
		if (sky) {
			for (int i = 0; i < 9; i++) {
				lf.skySH[i][0] = sky->Constants.IrradianceObjects[i].x;
				lf.skySH[i][1] = sky->Constants.IrradianceObjects[i].y;
				lf.skySH[i][2] = sky->Constants.IrradianceObjects[i].z;
				lf.skySH[i][3] = sky->Constants.IrradianceObjects[i].w;
			}
		}
		const UINT leafCnt = (UINT)sLeafInstances.size();
		lf.misc[0] = (float)leafCnt;
		lf.misc[1] = (pbr && pbr->Constants.Data.w > 0.0f) ? pbr->Constants.Data.w : 1.0f;
		lf.misc[2] = pbr ? pbr->Constants.LinearScales.z : 0.0f;
		lf.misc[3] = (float)DebugMode;

		const UInt32 leafCountData[4] = { leafCnt, 0u, 0u, 0u };
		if (UploadBufferChunked(ext, sLeafFrameBuf, 0u, &lf, (UINT)sizeof(lf)) &&
			UploadBufferChunked(ext, sLeafInstBuf, 0u, sLeafInstances.data(), leafCnt * (UINT)sizeof(GpuLeafInstance)) &&
			UploadBufferChunked(ext, sLeafIndBuf, 0u, sLeafIndirectCmds.data(), leafCnt * (UINT)sizeof(DrawIndexedIndirectCmd)) &&
			UploadBufferChunked(ext, sLeafCountBuf, 0u, leafCountData, sizeof(leafCountData))) {
			NVR_EXT_BINDLESS_DRAW_DESC ldd = {};
			ldd.pPipeline          = sLeafDrawPipe;
			ldd.TargetCount        = 4u;
			ldd.Targets[0]         = { rt0.ptr, 0, 0, FALSE };
			ldd.Targets[1]         = { rt1,     0, 0, FALSE };
			ldd.Targets[2]         = { rt2,     0, 0, FALSE };
			ldd.Targets[3]         = { rt3,     0, 0, FALSE };
			ldd.pDepthStencil      = &dsDesc;
			ldd.ViewportX          = (INT)activeX;
			ldd.ViewportY          = (INT)activeY;
			ldd.ViewportWidth      = activeW;
			ldd.ViewportHeight     = activeH;
			ldd.Multisample        = (d0.MultiSampleType != D3DMULTISAMPLE_NONE) ? TRUE : FALSE;
			ldd.CullMode           = NVR_EXT_CULL_NONE;
			ldd.StorageBufferCount = 4u;
			ldd.pStorageBuffers[0] = sLeafFrameBuf;
			ldd.pStorageBuffers[1] = sLeafInstBuf;
			ldd.pStorageBuffers[2] = sLeafVertBuf;
			ldd.pStorageBuffers[3] = sLeafDataBuf;
			ldd.pIndexBuffer       = sLeafIdxBuf;
			ldd.pIndirectArgs      = sLeafIndBuf;
			ldd.IndirectStride     = sizeof(DrawIndexedIndirectCmd);
			ldd.pCountBuffer       = sLeafCountBuf;
			ldd.CountOffset        = 0u;
			ldd.MaxDrawCount       = leafCnt;
			if (FAILED(sBindless->DrawBindlessIndirectCount(&ldd))) {
				sLeafActive = false;
				sClaimedLeafPasses.Clear();
			}
		} else {
			sLeafActive = false;
			sClaimedLeafPasses.Clear();
		}
		QueryPerformanceCounter(&lf1);
		const float leafMs = sQpcInvMs > 0.0 ? (float)((double)(lf1.QuadPart - lf0.QuadPart) * sQpcInvMs) : 0.0f;
		Stats.leafMs = leafMs;
		sLeafMsSum += leafMs;
	}

	// Defer ZFUNC=EQUAL MaterialPayload (+ Coat) until AFTER kRenderBatches / terrain / roads / grass finish
	// writing final world depth (prevents buried GDW objects under terrain/roads from stamping MaterialPayload through the ground).
	if (nearPayloadQueued || outerPayloadQueued) {
		sPendingPayload.valid       = true;
		sPendingPayload.hasNear     = nearPayloadQueued;
		sPendingPayload.hasOuter    = outerPayloadQueued;
		sPendingPayload.runTwoPass  = runTwoPass;
		sPendingPayload.hasCoated   = sHasCoatedInsts;
		sPendingPayload.reversed    = reversed;
		sPendingPayload.activeX     = activeX;
		sPendingPayload.activeY     = activeY;
		sPendingPayload.activeW     = activeW;
		sPendingPayload.activeH     = activeH;
		sPendingPayload.d0W         = d0.Width;
		sPendingPayload.d0H         = d0.Height;
		sPendingPayload.opBackCount = nearOpBack;
		sPendingPayload.opTwoCount  = nearOpTwo;
		sPendingPayload.alBackCount = nearAlBack;
		sPendingPayload.alTwoCount  = nearAlTwo;
		sPendingPayload.outerTotal  = outerTotalQueued;
		sPendingPayload.nearFrame   = nearFrameCopy;
		sPendingPayload.prevHizBuf  = prevHizBuf;
	}

	// Notify CapturedNormals that all three G-buffer targets were populated cleanly
	CapturedNormals::Drawn         = true;
	CapturedNormals::MaterialDrawn = true;
	CapturedNormals::AlbedoDrawn   = true;

	// Notify DeferredLamps / DeferredSun and ensure ManyLamps builds the world froxel table even if
	// GpuDrivenWorld claimed every D3D9 deferred pass in view (otherwise DeferredBindsThisSpan == 0
	// clears kFlagIntHasBinds and shuts off all point lights until a fallback D3D9 mesh enters view).
	if (DeferredLamps::Live)
		DeferredLamps::DeferredBindsThisSpan++;
	if (DeferredSun::Live && (sHasSunClaimed || hasOuter))
		DeferredSun::LightFreeBindsThisSpan++;
	if (ManyLamps::ListsFrame != ManyLamps::FrameId && !ManyLamps::TableFailed &&
		(ManyLamps::StandaloneLive || (DeferredLamps::Live && ManyLamps::WorldBuild()))) {
		ManyLamps::WorldDraw = true;
		ManyLamps::BuildTable();
	}

	LARGE_INTEGER rt0End;
	QueryPerformanceCounter(&rt0End);
	const float renderMs = sQpcInvMs > 0.0 ? (float)((double)(rt0End.QuadPart - rt0Start.QuadPart) * sQpcInvMs) : 0.0f;
	Stats.renderMs = renderMs;
	sRenderMsSum  += renderMs;
}

void RenderObjectMotion(IDirect3DDevice9* dev) {
	if (!sWorldDrawnThisFrame) return;
	sWorldDrawnThisFrame = false;

	const UInt32 frame = TheFrameRateManager ? TheFrameRateManager->FrameNumber : 0u;
	auto commitPrev = [&]() {
		sPrevBones.swap(sBones);
		sMotionPrevCam[0]   = sCamOrigin[0];
		sMotionPrevCam[1]   = sCamOrigin[1];
		sMotionPrevCam[2]   = sCamOrigin[2];
		sMotionPrevBoneSlot = sBoneRing;
		sMotionPrevFrame    = frame;
		sMotionPrevValid    = true;
	};

	if (!ObjectMotion::Live) {
		if (sMotionPrevValid) {
			sMotionPrevValid = false;
			sMotionHist.Clear();
			sPrevBones.clear();
		}
		Stats.motionDrawn = 0u;
		return;
	}
	if (!sReady || !sBindless || !dev || !IsMotionFastPathReady() || sWorldMsaa) {
		sMotionPrevValid = false;
		Stats.motionDrawn = 0u;
		return;
	}

	const bool cameraCut = !TheShaderManager || TheShaderManager->GameState.isCameraCut;
	const UInt32 motionCount = (UInt32)sMotionEntries.size();
	if (cameraCut || !sMotionPrevValid || sMotionPrevFrame != frame - 1u || motionCount == 0u) {
		commitPrev();
		Stats.motionDrawn = 0u;
		return;
	}

	ComPtr<IDirect3DSurface9> ds;
	if (FAILED(dev->GetDepthStencilSurface(&ds.ptr)) || !ds.ptr) {
		commitPrev();
		Stats.motionDrawn = 0u;
		return;
	}
	D3DSURFACE_DESC dsDesc = {};
	if (FAILED(ds.ptr->GetDesc(&dsDesc)) || dsDesc.MultiSampleType != D3DMULTISAMPLE_NONE || !dsDesc.Width || !dsDesc.Height) {
		commitPrev();
		Stats.motionDrawn = 0u;
		return;
	}
	if (!ObjectMotion::EnsureTarget(dev, dsDesc.Width, dsDesc.Height)) {
		commitPrev();
		Stats.motionDrawn = 0u;
		return;
	}

	ID3D9NvrExt* ext = DxvkCompute::Extension();
	if (!ext) {
		commitPrev();
		Stats.motionDrawn = 0u;
		return;
	}

	static GpuTimer gdwMotionTimer("  GDW: object motion");
	GpuProfileScope gdwMotionGpu(gdwMotionTimer, dev);
	HookTimer::Scope _htOm(HookTimer::kObjectMotionRender);

	// Re-upload near sLastWorldFrame if outer ring had to share sFrameBuf.
	if (!sOuterFrameBuf && !UploadBufferChunked(ext, sFrameBuf, 0, &sLastWorldFrame, sizeof(sLastWorldFrame))) {
		commitPrev();
		Stats.motionDrawn = 0u;
		return;
	}

	const UInt32 backCount = (UInt32)sMotionCmdsBack.size();
	const UInt32 twoCount  = (UInt32)sMotionCmdsTwo.size();
	const UInt32 totalCmds = backCount + twoCount;
	if (totalCmds == 0u || totalCmds > kMaxMotionInstances) {
		commitPrev();
		Stats.motionDrawn = 0u;
		return;
	}

	sMotionCmdsPack.clear();
	sMotionCmdsPack.reserve(totalCmds);
	sMotionCmdsPack.insert(sMotionCmdsPack.end(), sMotionCmdsBack.begin(), sMotionCmdsBack.end());
	sMotionCmdsPack.insert(sMotionCmdsPack.end(), sMotionCmdsTwo.begin(), sMotionCmdsTwo.end());

	if (!UploadBufferChunked(ext, sMotionInstBuf, 0, sMotionEntries.data(), motionCount * (UINT)sizeof(GpuMotionEntry)) ||
		!UploadBufferChunked(ext, sMotionIndBuf, 0, sMotionCmdsPack.data(), totalCmds * (UINT)sizeof(DrawIndexedIndirectCmd))) {
		commitPrev();
		Stats.motionDrawn = 0u;
		return;
	}

	dev->ColorFill(ObjectMotion::Surface, NULL, D3DCOLOR_ARGB(0, 0, 0, 0));

	MotionPushData pc = {};
	pc.camDeltaMaxSq[0] = (float)(sCamOrigin[0] - sMotionPrevCam[0]);
	pc.camDeltaMaxSq[1] = (float)(sCamOrigin[1] - sMotionPrevCam[1]);
	pc.camDeltaMaxSq[2] = (float)(sCamOrigin[2] - sMotionPrevCam[2]);
	pc.camDeltaMaxSq[3] = 512.0f * 512.0f;
	pc.meta[0] = motionCount;
	pc.meta[1] = sWorldInstCount;
	pc.meta[2] = kMaxVertices;
	pc.meta[3] = 0u;

	NVR_EXT_DEPTH_STENCIL dsState = {};
	dsState.pResource        = ds.ptr;
	dsState.DepthTest        = TRUE;
	dsState.DepthWrite       = FALSE;
	dsState.DepthCompare     = NVR_EXT_COMPARE_EQUAL;
	dsState.StencilReadMask  = 0xFFu;
	dsState.StencilWriteMask = 0xFFu;

	NVR_EXT_BINDLESS_DRAW_DESC dd = {};
	dd.pPipeline          = sMotionPipe;
	dd.TargetCount        = 1u;
	dd.Targets[0]         = { ObjectMotion::Surface, 0u, 0u, FALSE };
	dd.pDepthStencil      = &dsState;
	dd.ViewportX          = (INT)sWorldVpX;
	dd.ViewportY          = (INT)sWorldVpY;
	dd.ViewportWidth      = sWorldVpW;
	dd.ViewportHeight     = sWorldVpH;
	dd.Multisample        = FALSE;
	dd.StorageBufferCount = 6u;
	dd.pStorageBuffers[0] = sFrameBuf;
	dd.pStorageBuffers[1] = sInstanceBuf;
	dd.pStorageBuffers[2] = sVertexBuf;
	dd.pStorageBuffers[3] = sBoneBuf;
	dd.pStorageBuffers[4] = sMotionInstBuf;
	dd.pStorageBuffers[5] = sPrevBoneBuf;
	dd.pIndexBuffer       = sIndexBuf;
	dd.pIndirectArgs      = sMotionIndBuf;
	dd.IndirectStride     = sizeof(DrawIndexedIndirectCmd);
	dd.pCountBuffer       = nullptr;
	dd.pPushData          = &pc;
	dd.PushDataSize       = sizeof(pc);

	bool drawOk = true;
	if (backCount > 0u) {
		dd.CullMode       = NVR_EXT_CULL_BACK;
		dd.IndirectOffset = 0u;
		dd.MaxDrawCount   = backCount;
		if (FAILED(sBindless->DrawBindlessIndirectCount(&dd))) drawOk = false;
	}
	if (twoCount > 0u && drawOk) {
		dd.CullMode       = NVR_EXT_CULL_NONE;
		dd.IndirectOffset = backCount * (UINT)sizeof(DrawIndexedIndirectCmd);
		dd.MaxDrawCount   = twoCount;
		if (FAILED(sBindless->DrawBindlessIndirectCount(&dd))) drawOk = false;
	}

	if (drawOk) {
		ObjectMotion::GdwDrawnThisFrame = true;
		ObjectMotion::GdwDrawnCount = motionCount;
		sMotionDrawnCount = motionCount;
		Stats.motionDrawn = motionCount;
	} else {
		static bool sWarnedMotionDraw = false;
		if (!sWarnedMotionDraw) {
			sWarnedMotionDraw = true;
			Logger::Log("[WARNING] GpuDrivenWorld: Phase 7 ObjectMotion DrawBindlessIndirectCount failed");
		}
		Stats.motionDrawn = 0u;
	}
	commitPrev();
}

void RenderDeferredPayload(IDirect3DDevice9* dev) {
	if (!sPendingPayload.valid) return;
	const PendingPayloadState p = sPendingPayload;
	sPendingPayload.valid = false;
	if (!sReady || !CapturedNormals::InSpan || !dev || !sBindless) return;

	ComPtr<IDirect3DSurface9> ds;
	if (FAILED(dev->GetDepthStencilSurface(&ds.ptr)) || !ds.ptr) return;

	ID3D9NvrExt* ext = DxvkCompute::Extension();
	if (!ext) return;

	const bool wantPayload = CapturedNormals::PayloadCompiled && (CapturedNormals::MaterialPayloadSurface != nullptr);
	const bool wantCoat = p.hasNear && p.hasCoated && VmCoat::Ensure(dev, p.d0W, p.d0H);
	if (!wantPayload && !wantCoat) return;

	NVR_EXT_DEPTH_STENCIL dsDesc = {};
	dsDesc.pResource        = ds.ptr;
	dsDesc.DepthTest        = TRUE;
	dsDesc.DepthWrite       = FALSE;
	dsDesc.DepthCompare     = NVR_EXT_COMPARE_EQUAL;
	dsDesc.StencilReadMask  = 0xFFu;
	dsDesc.StencilWriteMask = 0xFFu;

	NVR_EXT_BINDLESS_DRAW_DESC drawDesc = {};
	drawDesc.pDepthStencil      = &dsDesc;
	drawDesc.ViewportX          = (INT)p.activeX;
	drawDesc.ViewportY          = (INT)p.activeY;
	drawDesc.ViewportWidth      = p.activeW;
	drawDesc.ViewportHeight     = p.activeH;
	drawDesc.Multisample        = FALSE;
	drawDesc.StorageBufferCount = 5u;
	drawDesc.pStorageBuffers[0] = sFrameBuf;
	drawDesc.pStorageBuffers[3] = sBoneBuf;
	drawDesc.pStorageBuffers[4] = sMaterialBuf;
	drawDesc.pIndirectArgs      = sIndirectBuf;
	drawDesc.IndirectStride     = sizeof(DrawIndexedIndirectCmd);
	drawDesc.pCountBuffer       = sCountBuf;

	auto emitEqDraws = [&](ID3D9NvrExtBindlessPipeline* pipe, UINT rBack, UINT cBack, UINT nBack, UINT rTwo, UINT cTwo, UINT nTwo) {
		drawDesc.pPipeline = pipe;
		if (nBack > 0u) {
			drawDesc.CullMode       = NVR_EXT_CULL_BACK;
			drawDesc.IndirectOffset = rBack * kMaxInstances * (UINT)sizeof(DrawIndexedIndirectCmd);
			drawDesc.CountOffset    = cBack * 4u;
			drawDesc.MaxDrawCount   = nBack;
			sBindless->DrawBindlessIndirectCount(&drawDesc);
		}
		if (nTwo > 0u) {
			drawDesc.CullMode       = NVR_EXT_CULL_NONE;
			drawDesc.IndirectOffset = rTwo * kMaxInstances * (UINT)sizeof(DrawIndexedIndirectCmd);
			drawDesc.CountOffset    = cTwo * 4u;
			drawDesc.MaxDrawCount   = nTwo;
			sBindless->DrawBindlessIndirectCount(&drawDesc);
		}
	};

	// 1. Outer ring using dedicated outer buffers so near sFrameBuf/sIndirectBuf/sCountBuf stay untouched (0 extra cull).
	if (p.hasOuter && wantPayload && sOuterPayloadPipe && p.outerTotal > 0u) {
		ID3D9NvrExtBuffer* outerVB = OuterRingLod::GetVertexBuffer();
		ID3D9NvrExtBuffer* outerIB = OuterRingLod::GetIndexBuffer();
		if (outerVB && outerIB && sOuterInstBuf) {
			const UInt32 pushOuter[4]   = { 1u, 0u, 0u, 0u };
			drawDesc.TargetCount        = 1u;
			drawDesc.Targets[0]         = { CapturedNormals::MaterialPayloadSurface, 0, 0, FALSE };
			drawDesc.Targets[1]         = {};
			drawDesc.Targets[2]         = {};
			drawDesc.Targets[3]         = {};
			drawDesc.pStorageBuffers[0] = sOuterFrameBuf ? sOuterFrameBuf : sFrameBuf;
			drawDesc.pStorageBuffers[1] = sOuterInstBuf;
			drawDesc.pStorageBuffers[2] = outerVB;
			drawDesc.pIndexBuffer       = outerIB;
			drawDesc.pIndirectArgs      = sOuterIndirectBuf ? sOuterIndirectBuf : sIndirectBuf;
			drawDesc.pCountBuffer       = sOuterCountBuf ? sOuterCountBuf : sCountBuf;
			drawDesc.pPushData          = pushOuter;
			drawDesc.PushDataSize       = sizeof(pushOuter);
			const UINT capDraws = (std::min<UINT>)(p.outerTotal, kMaxInstances);
			emitEqDraws(sOuterPayloadPipe, 0u, 0u, capDraws, 1u, 1u, capDraws);
			emitEqDraws(sOuterPayloadPipe, 4u, 8u, capDraws, 5u, 9u, capDraws);
			CapturedNormals::PayloadDrawn = true;
		}
	}

	// 2. Near GDW (uses untouched sFrameBuf/sIndirectBuf/sCountBuf when outer buffers are active).
	if (p.hasNear && !sInstances.empty()) {
		ID3D9NvrExtBindlessPipeline* eqPipe = nullptr;
		UINT eqTargets = 0u;
		if (wantCoat && wantPayload && sCoatPayloadPipe) {
			if (!VmCoat::ClearedThisFrame) {
				dev->ColorFill(VmCoat::CoatSurf, NULL, D3DCOLOR_ARGB(0, 0, 0, 0));
				dev->ColorFill(VmCoat::FlakeSurf, NULL, D3DCOLOR_ARGB(0, 0, 0, 0));
				VmCoat::ClearedThisFrame = true;
			}
			eqPipe = sCoatPayloadPipe;
			eqTargets = 3u;
			drawDesc.Targets[0] = { VmCoat::CoatSurf,  0, 0, FALSE };
			drawDesc.Targets[1] = { VmCoat::FlakeSurf, 0, 0, FALSE };
			drawDesc.Targets[2] = { CapturedNormals::MaterialPayloadSurface, 0, 0, FALSE };
			drawDesc.Targets[3] = {};
		} else if (wantCoat && sCoatPipe) {
			if (!VmCoat::ClearedThisFrame) {
				dev->ColorFill(VmCoat::CoatSurf, NULL, D3DCOLOR_ARGB(0, 0, 0, 0));
				dev->ColorFill(VmCoat::FlakeSurf, NULL, D3DCOLOR_ARGB(0, 0, 0, 0));
				VmCoat::ClearedThisFrame = true;
			}
			eqPipe = sCoatPipe;
			eqTargets = 2u;
			drawDesc.Targets[0] = { VmCoat::CoatSurf,  0, 0, FALSE };
			drawDesc.Targets[1] = { VmCoat::FlakeSurf, 0, 0, FALSE };
			drawDesc.Targets[2] = {};
			drawDesc.Targets[3] = {};
		} else if (wantPayload && sPayloadPipe) {
			eqPipe = sPayloadPipe;
			eqTargets = 1u;
			drawDesc.Targets[0] = { CapturedNormals::MaterialPayloadSurface, 0, 0, FALSE };
			drawDesc.Targets[1] = {};
			drawDesc.Targets[2] = {};
			drawDesc.Targets[3] = {};
		}

		if (eqPipe) {
			bool nearReady = true;
			if (p.hasOuter && (!sOuterFrameBuf || !sOuterIndirectBuf || !sOuterCountBuf)) {
				const UINT instCount = (UINT)sInstances.size();
				const UInt32 zeros[kStatsBytes / 4] = {};
				const NVR_EXT_RESOURCE_BINDING cullBindings[] = {
					{ 0, NVR_EXT_BIND_STORAGE_BUFFER, sFrameBuf,    0, 0, 0, FALSE },
					{ 1, NVR_EXT_BIND_STORAGE_BUFFER, sInstanceBuf, 0, 0, 0, FALSE },
					{ 2, NVR_EXT_BIND_STORAGE_BUFFER, p.prevHizBuf ? p.prevHizBuf : sDummyHizBuf, 0, 0, 0, FALSE },
					{ 3, NVR_EXT_BIND_STORAGE_BUFFER, sMidHizBuf,   0, 0, 0, FALSE },
					{ 4, NVR_EXT_BIND_STORAGE_BUFFER, sIndirectBuf, 0, 0, 0, FALSE },
					{ 5, NVR_EXT_BIND_STORAGE_BUFFER, sCountBuf,    0, 0, 0, FALSE },
					{ 6, NVR_EXT_BIND_STORAGE_BUFFER, sRejectedBuf, 0, 0, 0, FALSE },
				};
				nearReady = UploadBufferChunked(ext, sFrameBuf, 0, &p.nearFrame, sizeof(p.nearFrame)) &&
					UploadBufferChunked(ext, sCountBuf, 0, zeros, kStatsBytes);
				if (nearReady) {
					NVR_EXT_DISPATCH_DESC dd1 = {};
					dd1.pPipeline    = sCull1Pipe;
					dd1.BindingCount = _countof(cullBindings);
					dd1.pBindings    = cullBindings;
					dd1.GroupsX      = (instCount + 63u) / 64u;
					dd1.GroupsY      = 1u;
					dd1.GroupsZ      = 1u;
					if (FAILED(ext->Dispatch(&dd1))) nearReady = false;
					if (nearReady && p.runTwoPass) {
						NVR_EXT_DISPATCH_DESC dd2 = {};
						dd2.pPipeline    = sCull2Pipe;
						dd2.BindingCount = _countof(cullBindings);
						dd2.pBindings    = cullBindings;
						dd2.GroupsX      = (instCount + 63u) / 64u;
						dd2.GroupsY      = 1u;
						dd2.GroupsZ      = 1u;
						if (FAILED(ext->Dispatch(&dd2))) nearReady = false;
					}
				}
			}
			if (nearReady) {
				const UInt32 push1[4]       = { 1u, 0u, 0u, 0u };
				drawDesc.TargetCount        = eqTargets;
				drawDesc.pStorageBuffers[0] = sFrameBuf;
				drawDesc.pStorageBuffers[1] = sInstanceBuf;
				drawDesc.pStorageBuffers[2] = sVertexBuf;
				drawDesc.pIndexBuffer       = sIndexBuf;
				drawDesc.pIndirectArgs      = sIndirectBuf;
				drawDesc.pCountBuffer       = sCountBuf;
				drawDesc.pPushData          = push1;
				drawDesc.PushDataSize       = sizeof(push1);
				emitEqDraws(eqPipe, 0u, 0u, p.opBackCount, 1u, 1u, p.opTwoCount);
				emitEqDraws(eqPipe, 4u, 8u, p.alBackCount, 5u, 9u, p.alTwoCount);
				if (p.runTwoPass) {
					const UInt32 push2[4] = { 2u, 0u, 0u, 0u };
					drawDesc.pPushData    = push2;
					drawDesc.PushDataSize = sizeof(push2);
					emitEqDraws(eqPipe, 2u, 3u,  p.opBackCount, 3u, 4u,  p.opTwoCount);
					emitEqDraws(eqPipe, 6u, 10u, p.alBackCount, 7u, 11u, p.alTwoCount);
				}
				if (wantCoat) VmCoat::WorldDrawn = true;
				if (wantPayload) CapturedNormals::PayloadDrawn = true;
			}
		}
	}
}

void RenderBlendedOverlays(IDirect3DDevice9* dev, void* accumulator, UInt32 arg) {
	sClaimedBlendPasses.Clear();
	sBlendActive = false;
	sBlendClaimed = 0u;
	if (!sReady || !sBlendPipeReady || !sBindless || !dev || !accumulator || arg != 0u) return;
	if (IsMaterialDebugViewActive()) return;
	if (!sVertexBuf || !sIndexBuf || !sFrameBuf || !sBlendInstBuf || !sBlendIndirectBuf) return;

	ID3D9NvrExt* ext = DxvkCompute::Extension();
	if (!ext) return;

	sBlendInsts.clear();
	sBlendCmds.clear();
	std::vector<UInt32> bModeCount(8u, 0u);
	struct RawBlendItem {
		GpuWorldInstance inst;
		DrawIndexedIndirectCmd cmd;
		UInt8 bucket;
	};
	static thread_local std::vector<RawBlendItem> rawItems;
	rawItems.clear();

	UInt32 budgetMeshes = kMeshBudgetCount;
	UInt32 budgetBytes  = kMeshBudgetBytes;

	auto tryClaimBlend = [&](const BlendedLayerFix::RenderPassView* rpv) {
		if (!rpv || !rpv->geometry || rawItems.size() >= kMaxBlendInstances) return;
		if (sClaimedBlendPasses.Contains(rpv) || sClaimedPasses.Contains(rpv)) return;
		if (!GpuWorldEligibility::IsClaimableBlendNoLightPassId(rpv->passEnum)) return;
		NiGeometry* g = rpv->geometry;
		if (g->skinInstance) return;
		const UInt32 vt = *(const UInt32*)g;
		if (vt != kVtblTriShape && vt != kVtblTriStrips) return;
		const NiGeometryData* gd = g->geomData;
		const UInt32 dvt = gd ? *(const UInt32*)gd : 0u;
		if (dvt != kVtblTriShapeData && dvt != kVtblTriStripsData) return;

		const UInt8* prop = (const UInt8*)g->propertyState.m_spShadeProperty;
		const UInt32 propVt = prop ? *(const UInt32*)prop : 0u;
		const UInt32 shaderVt = g->shader ? *(const UInt32*)g->shader : 0u;
		if (!GpuWorldEligibility::IsClaimableNoLightShader(propVt, shaderVt, false)) return;

		const BSShaderProperty* pp = (const BSShaderProperty*)prop;
		if ((pp->m_usFlags.field & NiShadeProperty::kFirstPerson) != 0u) return;
		if (pp->fDepthBias != 0.0f || pp->fAlpha <= 0.001f || pp->fFadeAlpha <= 0.001f) return;

		const UInt32 fl0 = pp->ulFlags[0];
		const UInt32 fl1 = pp->ulFlags[1];
		if ((fl0 & 0x80000000u) == 0u) return; // require ZBuffer_Test
		if ((fl0 & ((1u << BSSP_REFRACTION) | (1u << BSSP_FIRE_REFRACTION))) != 0u) return;
		if ((fl1 & 0x00010000u) != 0u) return; // skip wireframe

		const NiAlphaProperty* alpha = g->propertyState.m_spAlphaProperty;
		if (!alpha || (alpha->flags & NiAlphaProperty::ALPHA_BLEND_MASK) == 0u) return;
		const UInt16 srcB = (UInt16)((alpha->flags >> 1) & 0xFu);
		const UInt16 dstB = (UInt16)((alpha->flags >> 5) & 0xFu);
		const int mode = GpuWorldEligibility::ClassifyBlendMode(srcB, dstB);
		if (mode < 0) return;

		const bool isDecal = (fl0 & (1u << BSSP_DECAL)) != 0u;
		if (!isDecal && !BlendedLayerFix::IsNoLightSurfaceOverlay(g, rpv->passEnum)) return;

		UInt16 alphaTestFunc = 0u;
		const bool alphaTest = (alpha->flags & NiAlphaProperty::TEST_ENABLE_MASK) != 0u;
		if (alphaTest) {
			alphaTestFunc = (UInt16)((alpha->flags >> 10) & 7u);
			if (alphaTestFunc != 4u && alphaTestFunc != 6u) return;
		}

		// Accept only real NiSourceTexture* or null (for vertex-color-only AO shells).
		UINT diffSlot = 0u;
		NiTexture* baseTex = *(NiTexture* const*)(prop + 0x60u);
		if (baseTex) {
			if (*(const UInt32*)baseTex != Ring0Classifier::kVtblNiSourceTexture) return;
			if (!RegisterSourceTexture((NiSourceTexture*)baseTex, diffSlot)) return;
		}

		const CachedMesh* mesh = GetOrUploadMesh(gd->m_pkBuffData, false, 0u, 0u, budgetMeshes, budgetBytes, true);
		if (!mesh || mesh->indexCount < 3u) return;

		const NiTransform& xf = g->m_worldTransform;
		const float sc = xf.scale;
		const auto& r = xf.rot.data;
		const float det =
			r[0][0] * (r[1][1] * r[2][2] - r[1][2] * r[2][1]) -
			r[0][1] * (r[1][0] * r[2][2] - r[1][2] * r[2][0]) +
			r[0][2] * (r[1][0] * r[2][1] - r[1][1] * r[2][0]);
		const NiStencilProperty* stencil = (const NiStencilProperty*)g->propertyState.m_spStencilProperty;
		const bool drawCw = stencil && stencil->GetDrawMode() == NiStencilProperty::DRAW_CW;
		const bool twoSided = (stencil && stencil->GetDrawMode() == NiStencilProperty::DRAW_BOTH) || (((det * sc) < 0.0f) != drawCw);

		const UInt32 clampMode = *(const UInt32*)(prop + 0x6Cu);
		const bool clampU = (clampMode == 0u || clampMode == 1u);
		const bool clampV = (clampMode == 0u || clampMode == 2u);
		const bool hasVColor = (rpv->passEnum == 0x43u || rpv->passEnum == 0x45u || rpv->passEnum == 0x4Bu || rpv->passEnum == 0x4Du);
		const float alphaRef = alphaTest
			? ((alphaTestFunc == 4u)
				? ((alpha->alphaTestRef >= 255u) ? 1.01f : ((float)alpha->alphaTestRef + 0.5f) / 255.0f)
				: ((float)alpha->alphaTestRef / 255.0f))
			: 0.0f;

		UInt32 flags = 0u;
		if (twoSided)  flags |= kFlagTwoSided;
		if (alphaTest) flags |= kFlagAlphaTest;
		if (clampU)    flags |= kFlagClampU;
		if (clampV)    flags |= kFlagClampV;
		if (hasVColor) flags |= kFlagHasVColor;
		if (isDecal)   flags |= kFlagDecal;

		GpuWorldInstance inst = {};
		inst.row0[0] = r[0][0] * sc; inst.row0[1] = r[0][1] * sc; inst.row0[2] = r[0][2] * sc;
		inst.row0[3] = (float)((double)xf.pos.x - sCamOrigin[0]);
		inst.row1[0] = r[1][0] * sc; inst.row1[1] = r[1][1] * sc; inst.row1[2] = r[1][2] * sc;
		inst.row1[3] = (float)((double)xf.pos.y - sCamOrigin[1]);
		inst.row2[0] = r[2][0] * sc; inst.row2[1] = r[2][1] * sc; inst.row2[2] = r[2][2] * sc;
		inst.row2[3] = (float)((double)xf.pos.z - sCamOrigin[2]);
		inst.bmin[3] = alphaRef;
		inst.bmax[3] = std::clamp(pp->fAlpha * pp->fFadeAlpha, 0.0f, 1.0f);
		inst.geom[0] = mesh->firstIndex;
		inst.geom[1] = mesh->indexCount;
		inst.geom[2] = mesh->vertexOffset;
		inst.geom[3] = flags;
		inst.tex[0]  = diffSlot;

		const NiMaterialProperty* mat = (const NiMaterialProperty*)g->propertyState.m_spMaterialProperty;
		if (mat) {
			const float emitMult = (std::max)(mat->fEmitMult, 0.0f);
			inst.matParams[2]  = mat->emit.r * emitMult;
			inst.matParams[3]  = mat->emit.g * emitMult;
			inst.matParams2[0] = mat->emit.b * emitMult;
		}

		RawBlendItem item = {};
		item.inst = inst;
		item.cmd.indexCount = mesh->indexCount;
		item.cmd.instanceCount = 1u;
		item.cmd.firstIndex = mesh->firstIndex;
		item.cmd.vertexOffset = (int)mesh->vertexOffset;
		item.bucket = (UInt8)(mode * 2 + (twoSided ? 1 : 0));
		rawItems.push_back(item);
		bModeCount[item.bucket]++;
		sClaimedBlendPasses.Insert(rpv);
	};

	const UInt8* acc = (const UInt8*)accumulator;
	const UInt32 renCount = *(const UInt32*)(acc + 0x18C);
	const UInt32 clampedCount = renCount < 2u ? renCount : 2u;
	for (UInt32 r = 0u; r < clampedCount; r++) {
		UInt8* renderer = *(UInt8* const*)(acc + 0x174 + 4u * r);
		if (!renderer) continue;
		const auto* ungrouped = *(const BlendedLayerFix::GeometryGroupView* const*)(renderer + 0x70 + 4u * arg);
		if (ungrouped && ungrouped->passHead && ungrouped->usCount <= 16384u) {
			for (const BlendedLayerFix::PassNode* n = ungrouped->passHead; n; n = n->next)
				tryClaimBlend(n->pass);
		}
		const auto* list = (const BlendedLayerFix::AlphaListView*)(renderer + 0x78 + 0x0C * arg);
		if (list->head && list->count > 0u && list->count <= 16384u) {
			UInt32 seen = 0u;
			for (const BlendedLayerFix::AlphaListNode* node = list->head; node && seen < list->count; node = node->next, ++seen) {
				if (!node->group || !node->group->passHead) continue;
				for (const BlendedLayerFix::PassNode* n = node->group->passHead; n; n = n->next)
					tryClaimBlend(n->pass);
			}
		}
	}

	if (rawItems.empty()) return;

	// Pack contiguous instances + indirect commands grouped by [mode 0..3][cull 0..1].
	UInt32 bOffsets[8] = {};
	UInt32 cursor = 0u;
	for (UInt32 b = 0u; b < 8u; b++) {
		bOffsets[b] = cursor;
		cursor += bModeCount[b];
	}
	sBlendInsts.resize(cursor);
	sBlendCmds.resize(cursor);
	UInt32 bWrite[8];
	memcpy(bWrite, bOffsets, sizeof(bOffsets));
	for (const RawBlendItem& it : rawItems) {
		const UInt32 idx = bWrite[it.bucket]++;
		sBlendInsts[idx] = it.inst;
		DrawIndexedIndirectCmd cmd = it.cmd;
		cmd.firstInstance = idx;
		sBlendCmds[idx] = cmd;
	}

	if (!sBlendFrameValid) {
		if (!UploadBufferChunked(ext, sFrameBuf, 0, &sLastWorldFrame, sizeof(sLastWorldFrame))) {
			sClaimedBlendPasses.Clear();
			return;
		}
		sBlendFrameValid = true;
	}
	if (!UploadBufferChunked(ext, sBlendInstBuf, 0, sBlendInsts.data(), (UINT)(sBlendInsts.size() * sizeof(GpuWorldInstance))) ||
		!UploadBufferChunked(ext, sBlendIndirectBuf, 0, sBlendCmds.data(), (UINT)(sBlendCmds.size() * sizeof(DrawIndexedIndirectCmd)))) {
		sClaimedBlendPasses.Clear();
		return;
	}

	IDirect3DSurface9* rt0 = nullptr;
	IDirect3DSurface9* ds  = nullptr;
	if (FAILED(dev->GetRenderTarget(0, &rt0)) || !rt0 || FAILED(dev->GetDepthStencilSurface(&ds)) || !ds) {
		if (rt0) rt0->Release();
		if (ds) ds->Release();
		sClaimedBlendPasses.Clear();
		return;
	}

	D3DVIEWPORT9 vp = {};
	dev->GetViewport(&vp);
	const bool reversed = TheRenderManager && TheRenderManager->IsReversedDepth();
	NVR_EXT_DEPTH_STENCIL dsDesc = {};
	dsDesc.pResource    = ds;
	dsDesc.DepthTest    = TRUE;
	dsDesc.DepthWrite   = FALSE;
	dsDesc.DepthCompare = reversed ? NVR_EXT_COMPARE_GREATER_EQUAL : NVR_EXT_COMPARE_LESS_EQUAL;

	ID3D9NvrExtBindlessPipeline* pipes[4] = { sBlendAlphaPipe, sBlendAddPipe, sBlendAddPipe, sBlendMulPipe };
	for (UInt32 b = 0u; b < 8u; b++) {
		if (bModeCount[b] == 0u) continue;
		const UInt32 mode = b >> 1u;
		const bool twoSided = (b & 1u) != 0u;
		const UInt32 push[4] = { mode, 0u, 0u, 0u };
		NVR_EXT_BINDLESS_DRAW_DESC dd = {};
		dd.pPipeline          = pipes[mode];
		dd.TargetCount        = 1u;
		dd.Targets[0]         = { rt0, 0u, 0u, FALSE };
		dd.pDepthStencil      = &dsDesc;
		dd.ViewportX          = (INT)vp.X;
		dd.ViewportY          = (INT)vp.Y;
		dd.ViewportWidth      = vp.Width;
		dd.ViewportHeight     = vp.Height;
		dd.CullMode           = twoSided ? NVR_EXT_CULL_NONE : NVR_EXT_CULL_BACK;
		dd.StorageBufferCount = 3u;
		dd.pStorageBuffers[0] = sFrameBuf;
		dd.pStorageBuffers[1] = sBlendInstBuf;
		dd.pStorageBuffers[2] = sVertexBuf;
		dd.pIndexBuffer       = sIndexBuf;
		dd.pIndirectArgs      = sBlendIndirectBuf;
		dd.IndirectOffset     = bOffsets[b] * (UINT)sizeof(DrawIndexedIndirectCmd);
		dd.IndirectStride     = (UINT)sizeof(DrawIndexedIndirectCmd);
		dd.pCountBuffer       = nullptr;
		dd.MaxDrawCount       = bModeCount[b];
		dd.pPushData          = push;
		dd.PushDataSize       = sizeof(push);
		sBindless->DrawBindlessIndirectCount(&dd);
	}

	rt0->Release();
	ds->Release();
	sBlendActive = true;
	sBlendClaimed = (UInt32)sBlendInsts.size();
}

void BeginShadowFrame() {
	RefreshSettings();
	if (sWanted && sReady) SyncCellAndPools();
	if (sWanted && sAssetExt && sReady && !sOuterTickedThisFrame &&
	    TheShaderManager && TheShaderManager->GameState.isExterior &&
	    DeferredRenderer::SunRuns() && OnePassDepth::Mode == 0 && !IsMaterialDebugViewActive() &&
	    TheRenderManager && TheRenderManager->device) {
		bool outerBindlessFull = false;
		OuterRingLod::Tick(TheRenderManager->device, sAssetExt, &outerBindlessFull);
		sOuterTickedThisFrame = true;
		if (outerBindlessFull) sBindlessHitFull = true;
	}
	sShadowInstCursor   = 0u;
	sShadowBoneCursor   = 0u;
	sShadowIndCursor    = 0u;
	sShadowBudgetMeshes = 0u;
	sShadowBudgetBytes  = 0u;
	sShadowClaimed      = 0u;
	sShadowSkinned      = 0u;
	sShadowFallback     = 0u;
	sShadowCascades     = 0u;
	sShadowMs           = 0.0f;
	sRing0ShadowCascades = 0u;
	sRing0ShadowSkipped  = 0u;
	sCubeClaimed        = 0u;
	sCubeSkinned        = 0u;
	sCubeFallback       = 0u;
	sCubeFaces          = 0u;
	sCubeMs             = 0.0f;
	sFrameTexCache.Clear();
	sFrameRawTexCache.Clear();
	sFrameShadowSkinCache.Clear();
	sFrameShadowRigidCache.Clear();
	sFrameBuiltSkinCache.Clear();
	sFrameBuiltSkinBones.clear();
	sFrameBuiltSkinFrame = TheFrameRateManager ? TheFrameRateManager->FrameNumber : 0u;
	sFramePlantClassCache.Clear();
	sPendingShadowSkins.clear();

	Stats.shadowClaimed  = 0u;
	Stats.shadowSkinned  = 0u;
	Stats.shadowFallback = 0u;
	Stats.shadowCascades = 0u;
	Stats.shadowMs       = 0.0f;
	Stats.ring0ShadowCascades = 0u;
	Stats.ring0ShadowSkipped  = 0u;
	Stats.cubeClaimed    = 0u;
	Stats.cubeSkinned    = 0u;
	Stats.cubeFallback   = 0u;
	Stats.cubeFaces      = 0u;
	Stats.cubeMs         = 0.0f;
}

bool IsRing0SunShadowActive() {
	return sWanted && sReady && sRing0Ready && sRing0ShadowReady && sRing0Wanted && sRing0BypassWanted &&
		!IsMaterialDebugViewActive() && !RtPathTrace::Replacing() &&
		TheShaderManager && TheShaderManager->GameState.isExterior &&
		Ring0World::WholeNodeCount() > 0u && Ring0World::HighWaterSlots() > 0u;
}

bool IsRing0SunShadowBypassed(const void* fadeNode) {
	if (!IsRing0SunShadowActive() || !Ring0World::IsWholeNodeRetained(fadeNode)) return false;
	sRing0ShadowSkipped++;
	return true;
}

bool IsRing0SunShadowBypassedRef(const void* refr) {
	if (!IsRing0SunShadowActive() || !Ring0World::IsWholeRefRetained(refr)) return false;
	sRing0ShadowSkipped++;
	return true;
}

namespace {
	void RenderShadowPassInternal(
		IDirect3DDevice9* dev,
		const D3DXMATRIX& lightVP,
		const D3DVIEWPORT9& vp,
		RenderPass* opaquePass,
		RenderPass* alphaPass,
		RenderPass* skinnedPass,
		bool twoSided,
		bool skinnedAlphaTest,
		float landDrop,
		const std::unordered_set<NiGeometry*>* landSet,
		bool isCube,
		const D3DXVECTOR3& eyeRel,
		float cubeRange,
		bool minBlend,
		int sunCascadeIdx = -1,
		float sunMinRadius = 0.0f,
		bool includeRing0Static = false,
		bool allowRing0Alpha = true) {
		if (!sWanted || !dev || !TheRenderManager) return;
		const bool wantOuterSun = !isCube && (sunCascadeIdx >= 0) && OuterRingLod::HasRenderableData()
			&& OuterRingLod::GetVertexBuffer() && OuterRingLod::GetIndexBuffer();
		const bool wantRing0Sun = !isCube && includeRing0Static && IsRing0SunShadowActive();
		if (!wantOuterSun && !wantRing0Sun &&
			(!opaquePass || opaquePass->GeometryList.empty()) &&
			(!alphaPass || alphaPass->GeometryList.empty()) &&
			(!skinnedPass || skinnedPass->GeometryList.empty())) {
			return;
		}
		if (!EnsureInitialized() || !vp.Width || !vp.Height) return;
		ID3D9NvrExtBindlessPipeline* opaquePipe = isCube
			? (minBlend ? sCubeShadowMinOpaquePipe : sCubeShadowOpaquePipe)
			: sShadowOpaquePipe;
		ID3D9NvrExtBindlessPipeline* alphaPipe  = isCube
			? (minBlend ? sCubeShadowMinAlphaPipe  : sCubeShadowAlphaPipe)
			: sShadowAlphaPipe;
		if (!opaquePipe || !alphaPipe) return;

		ComPtr<IDirect3DSurface9> rt0, ds;
		if (FAILED(dev->GetRenderTarget(0, &rt0.ptr)) || !rt0.ptr) return;
		if (FAILED(dev->GetDepthStencilSurface(&ds.ptr)) || !ds.ptr) return;
		D3DSURFACE_DESC d0 = {};
		if (FAILED(rt0.ptr->GetDesc(&d0))) return;

		static GpuTimer gdwSunShadowTimer("  GDW: sun shadows");
		static GpuTimer gdwCubeShadowTimer("  GDW: point shadows");
		GpuProfileScope gdwShadowGpu(isCube ? gdwCubeShadowTimer : gdwSunShadowTimer, dev);

		if (sQpcInvMs == 0.0) {
			LARGE_INTEGER freq;
			QueryPerformanceFrequency(&freq);
			sQpcInvMs = freq.QuadPart > 0 ? (1000.0 / (double)freq.QuadPart) : 0.0;
		}
		LARGE_INTEGER t0;
		QueryPerformanceCounter(&t0);

		const double cam[3] = {
			TheRenderManager->CameraPosition.x,
			TheRenderManager->CameraPosition.y,
			TheRenderManager->CameraPosition.z
		};
		const UInt32 instBase = sShadowInstCursor;
		const UInt32 boneBase = sShadowBoneCursor;

		sShadowInstScratch.clear();
		sShadowBoneScratch.clear();
		sPendingShadowSkins.clear();
		for (auto& b : sShadowIndBuckets) b.clear();

		UInt32& claimedStat  = isCube ? sCubeClaimed  : sShadowClaimed;
		UInt32& skinnedStat  = isCube ? sCubeSkinned  : sShadowSkinned;
		UInt32& fallbackStat = isCube ? sCubeFallback : sShadowFallback;

		const bool checkCloth = ClothWind::S.On && ClothWind::S.CompiledIn;
		const bool checkPlant = !isCube && PlantWind::StaticsOn;

		for (int i = 0; i < 3; i++) sShadowOrigScratch[i].clear();
		auto restoreShadowPasses = [&]() {
			RenderPass* passes[3] = { opaquePass, alphaPass, skinnedPass };
			for (int i = 0; i < 3; i++) {
				if (!passes[i] || sShadowOrigScratch[i].empty()) continue;
				while (!passes[i]->GeometryList.empty()) passes[i]->GeometryList.pop();
				for (auto it = sShadowOrigScratch[i].rbegin(); it != sShadowOrigScratch[i].rend(); ++it)
					passes[i]->GeometryList.push(*it);
			}
			sShadowInstScratch.clear();
			sShadowBoneScratch.clear();
			sPendingShadowSkins.clear();
			for (auto& b : sShadowIndBuckets) b.clear();
		};

		auto processPass = [&](int passSlot, RenderPass* pass, bool forceAlpha, bool expectSkinned) {
			if (!pass || pass->GeometryList.empty()) return;
			auto& origList = sShadowOrigScratch[passSlot];
			origList.clear();
			sShadowKeepScratch.clear();
			while (!pass->GeometryList.empty()) {
				NiGeometry* g = pass->GeometryList.top();
				pass->GeometryList.pop();
				if (g) origList.push_back(g);
			}

			const size_t nOrig = origList.size();
			for (size_t gi = 0u; gi < nOrig; gi++) {
				if (gi + 2u < nOrig) {
					_mm_prefetch((const char*)origList[gi + 2u], _MM_HINT_T0);
					_mm_prefetch((const char*)origList[gi + 2u] + 128, _MM_HINT_T0);
				}
				if (gi + 1u < nOrig) {
					const NiGeometry* ng = origList[gi + 1u];
					if (ng->propertyState.m_spShadeProperty)
						_mm_prefetch((const char*)ng->propertyState.m_spShadeProperty + 192, _MM_HINT_T0);
					if (ng->geomData) {
						_mm_prefetch((const char*)ng->geomData, _MM_HINT_T0);
						if (ng->geomData->m_pkBuffData)
							_mm_prefetch((const char*)ng->geomData->m_pkBuffData, _MM_HINT_T0);
					}
				}
				NiGeometry* g = origList[gi];
				const UInt32 vt = *(const UInt32*)g;
				if (vt != kVtblTriShape && vt != kVtblTriStrips) {
					sShadowKeepScratch.push_back(g);
					fallbackStat++;
					continue;
				}
				const NiGeometryData* gd = g->geomData;
				const UInt32 dvt = gd ? *(const UInt32*)gd : 0u;
				if (dvt != kVtblTriShapeData && dvt != kVtblTriStripsData) {
					sShadowKeepScratch.push_back(g);
					fallbackStat++;
					continue;
				}

				NiSkinInstance* skin = g->skinInstance;
				const bool isSkinned = (skin != nullptr);
				if (isSkinned != expectSkinned) {
					sShadowKeepScratch.push_back(g);
					fallbackStat++;
					continue;
				}

				const BSShaderProperty* shade = (const BSShaderProperty*)g->propertyState.m_spShadeProperty;
				const UInt32 shadeVt = shade ? *(const UInt32*)shade : 0u;
				if (!GpuWorldEligibility::IsClaimableShadowProp(shadeVt)) {
					sShadowKeepScratch.push_back(g);
					fallbackStat++;
					continue;
				}
				NiSourceTexture* const* t0Ptr = ((const BSShaderPPLightingProperty*)shade)->ppTextures[0];
				NiSourceTexture* diffuseTex = t0Ptr ? *t0Ptr : nullptr;

				// Leave any wind-animated cloth (or uncached skinned cloth verdict) on D3D9; run static PlantWind on GPU in sun shadows
				bool windKeep = false;
				float plantC[24] = {};
				bool hasPlantWind = false;
				if (checkCloth) {
					if (!diffuseTex || !diffuseTex->ddsPath1) {
						if (isSkinned) windKeep = true;
					} else if (ClothWind::ClassifyTexture(diffuseTex)) {
						windKeep = true;
					} else if (isSkinned && ClothWind::S.AutoDetect) {
						const ClothWind::Verdict* cv = ClothWind::LookupCachedVerdict(gd);
						if (!cv || cv->state == 2)
							windKeep = true;
					}
				}
				if (!windKeep && !isSkinned && checkPlant && diffuseTex && diffuseTex->ddsPath1) {
					bool isPlantTex = false;
					if (const UInt8* cachedPlant = sFramePlantClassCache.Find(diffuseTex)) {
						isPlantTex = (*cachedPlant != 0u);
					} else {
						isPlantTex = PlantWind::ClassifyTexture(diffuseTex);
						sFramePlantClassCache.InsertOrAssign(diffuseTex, isPlantTex ? 1u : 0u);
					}
					if (isPlantTex) {
						if (PlantWind::ComputeParams(g, diffuseTex, plantC))
							hasPlantWind = true;
						else
							windKeep = true;
					}
				}
				if (windKeep) {
					sShadowKeepScratch.push_back(g);
					fallbackStat++;
					continue;
				}

				bool wantAlpha = false;
				if (forceAlpha) {
					wantAlpha = (diffuseTex != nullptr);
				} else if (isSkinned && skinnedAlphaTest) {
					const NiAlphaProperty* alpha = g->propertyState.m_spAlphaProperty;
					wantAlpha = alpha &&
						(alpha->flags & (NiAlphaProperty::ALPHA_BLEND_MASK | NiAlphaProperty::TEST_ENABLE_MASK)) != 0u &&
						diffuseTex != nullptr;
				}

				UINT diffSlot = 0u;
				if (wantAlpha) {
					const NiAlphaProperty* shAlpha = g->propertyState.m_spAlphaProperty;
					const bool shAlphaTest = shAlpha && (shAlpha->flags & NiAlphaProperty::TEST_ENABLE_MASK) != 0u &&
						(shAlpha->flags & NiAlphaProperty::ALPHA_BLEND_MASK) == 0u;
					const bool useAlphaCovMip = !isSkinned && shAlphaTest &&
						(hasPlantWind || (diffuseTex && AlphaCoverageMips::IsFoliageTexture(diffuseTex, diffuseTex->ddsPath1, sInnerFrameSeq)));
					bool okTex = false;
					if (useAlphaCovMip) {
						const UInt16 fn = (UInt16)((shAlpha->flags >> 10) & 7u);
						const float ref = (fn == 4u)
							? ((shAlpha->alphaTestRef >= 255u) ? 1.01f : ((float)shAlpha->alphaTestRef + 0.5f) / 255.0f)
							: ((float)shAlpha->alphaTestRef / 255.0f);
						okTex = RegisterAlphaCoverageTexture(diffuseTex, ref, false, diffSlot);
					} else {
						okTex = RegisterSourceTexture(diffuseTex, diffSlot);
					}
					if (!okTex) {
						sShadowKeepScratch.push_back(g);
						fallbackStat++;
						continue;
					}
				}

				const NiStencilProperty* stencil = (const NiStencilProperty*)g->propertyState.m_spStencilProperty;
				const bool drawBoth = stencil && stencil->GetDrawMode() == NiStencilProperty::DRAW_BOTH;
				const bool drawCw   = stencil && stencil->GetDrawMode() == NiStencilProperty::DRAW_CW;

				if (!isSkinned) {
					if (instBase + (UInt32)sShadowInstScratch.size() + 1u > kMaxShadowInstances ||
						(hasPlantWind && (boneBase + (UInt32)(sShadowBoneScratch.size() / 12u) + 2u > kMaxShadowBones ||
							boneBase + (UInt32)(sShadowBoneScratch.size() / 12u) > 65534u))) {
						sShadowKeepScratch.push_back(g);
						fallbackStat++;
						continue;
					}
					const CachedMesh* mesh = nullptr;
					{
						if (const CachedMesh* const* rit = sFrameShadowRigidCache.Find(gd->m_pkBuffData)) {
							mesh = *rit;
							if (mesh) mesh->lastUsedFrame = sInnerFrameSeq;
						} else {
							mesh = GetOrUploadMesh(gd->m_pkBuffData, false, 0u, 0u, sShadowBudgetMeshes, sShadowBudgetBytes, false);
							sFrameShadowRigidCache.InsertOrAssign(gd->m_pkBuffData, mesh);
						}
					}
					if (!mesh) {
						sShadowKeepScratch.push_back(g);
						fallbackStat++;
						continue;
					}

					UInt32 plantBoneBase = 0u;
					if (hasPlantWind) {
						plantBoneBase = boneBase + (UInt32)(sShadowBoneScratch.size() / 12u);
						const size_t base = sShadowBoneScratch.size();
						sShadowBoneScratch.resize(base + 24u);
						std::memcpy(&sShadowBoneScratch[base], plantC, 24u * sizeof(float));
					}

					const NiTransform& xf = g->m_worldTransform;
					const float sc = xf.scale;
					const auto& r = xf.rot.data;
					const float det =
						r[0][0] * (r[1][1] * r[2][2] - r[1][2] * r[2][1]) -
						r[0][1] * (r[1][0] * r[2][2] - r[1][2] * r[2][0]) +
						r[0][2] * (r[1][0] * r[2][1] - r[1][1] * r[2][0]);
					const bool flipped = ((det * sc) < 0.0f) != drawCw;
					const int bucket = (wantAlpha ? 2 : 0) + ((twoSided || drawBoth || flipped) ? 1 : 0);

					GpuShadowInstance inst = {};
					inst.row0[0] = r[0][0] * sc; inst.row0[1] = r[0][1] * sc; inst.row0[2] = r[0][2] * sc;
					inst.row0[3] = (float)((double)xf.pos.x - cam[0]);
					inst.row1[0] = r[1][0] * sc; inst.row1[1] = r[1][1] * sc; inst.row1[2] = r[1][2] * sc;
					inst.row1[3] = (float)((double)xf.pos.y - cam[1]);
					inst.row2[0] = r[2][0] * sc; inst.row2[1] = r[2][1] * sc; inst.row2[2] = r[2][2] * sc;
					inst.row2[3] = (float)((double)xf.pos.z - cam[2]);
					if (!isCube && landDrop > 0.0f && landSet && landSet->count(g) != 0)
						inst.row2[3] -= landDrop;
					inst.info[0] = hasPlantWind ? kFlagPlantWind : 0u;
					inst.info[1] = diffSlot;
					inst.info[2] = plantBoneBase;

					const UInt32 globalInstIdx = instBase + (UInt32)sShadowInstScratch.size();
					sShadowInstScratch.push_back(inst);
					sShadowIndBuckets[bucket].push_back({ mesh->indexCount, 1u, mesh->firstIndex, (SInt32)mesh->vertexOffset, globalInstIdx });
					claimedStat++;
				} else {
					// Never force TwoSidedCasters (NVR_EXT_CULL_NONE) onto closed skinned character meshes
					// in sun cascades (matching SkinnedGeoShadowRenderPass::RenderGeometry); double-sided parts carry DRAW_BOTH.
					const int bucket = (wantAlpha ? 2 : 0) + (((isCube && twoSided) || drawBoth || drawCw) ? 1 : 0);
					if (const CachedShadowSkin* cachedSkin = sFrameShadowSkinCache.Find(skin)) {
						const CachedShadowSkin& cs = *cachedSkin;
						if (instBase + (UInt32)sShadowInstScratch.size() + cs.partCount > kMaxShadowInstances) {
							sShadowKeepScratch.push_back(g);
							fallbackStat++;
							continue;
						}
						for (UInt32 i = 0; i < cs.partCount; i++) {
							GpuShadowInstance inst = {};
							inst.row0[0] = 1.0f; inst.row1[1] = 1.0f; inst.row2[2] = 1.0f;
							inst.info[0] = kFlagSkinned;
							inst.info[1] = diffSlot;
							inst.info[2] = cs.partBoneBase[i];
							const UInt32 globalInstIdx = instBase + (UInt32)sShadowInstScratch.size();
							sShadowInstScratch.push_back(inst);
							sShadowIndBuckets[bucket].push_back({ cs.meshes[i]->indexCount, 1u, cs.meshes[i]->firstIndex, (SInt32)cs.meshes[i]->vertexOffset, globalInstIdx });
						}
						claimedStat++;
						skinnedStat++;
						continue;
					}

					SkinnedPrep skinPrep;
					if (!PrepareSkinnedPartitions(skin, cam, false, skinPrep)) {
						if (!skinPrep.unrenderable) {
							sShadowKeepScratch.push_back(g);
							fallbackStat++;
						}
						continue;
					}
					if (instBase + (UInt32)sShadowInstScratch.size() + skinPrep.partCount > kMaxShadowInstances ||
						boneBase + (UInt32)(sShadowBoneScratch.size() / 12u) + skinPrep.totalBones > kMaxShadowBones) {
						sShadowKeepScratch.push_back(g);
						fallbackStat++;
						continue;
					}
					bool meshOk = true;
					for (UInt32 i = 0; i < skinPrep.partCount; i++) {
						const NiSkinPartition::Partition* part = skinPrep.parts[i];
						skinPrep.meshes[i] = GetOrUploadMesh(part->BuffData, true, part->Bones, part->BonesPerVertex ? part->BonesPerVertex : 4u, sShadowBudgetMeshes, sShadowBudgetBytes, false);
						if (!skinPrep.meshes[i]) { meshOk = false; break; }
					}
					if (!meshOk) {
						sShadowKeepScratch.push_back(g);
						fallbackStat++;
						continue;
					}

					CachedShadowSkin newCached = {};
					newCached.partCount = skinPrep.partCount;
					for (UInt32 i = 0; i < skinPrep.partCount; i++) {
						const NiSkinPartition::Partition* part = skinPrep.parts[i];
						const CachedMesh* pm = skinPrep.meshes[i];
						const UInt32 partBoneBase = boneBase + (UInt32)(sShadowBoneScratch.size() / 12u);
						const size_t base = sShadowBoneScratch.size();
						sShadowBoneScratch.resize(base + (size_t)part->Bones * 12u);
						for (UInt32 b = 0; b < part->Bones; b++) {
							memcpy(&sShadowBoneScratch[base + (size_t)b * 12u], &sTmpSkinBones[(size_t)part->pBones[b] * 12u], 12u * sizeof(float));
						}

						newCached.meshes[i]       = pm;
						newCached.partBoneBase[i] = partBoneBase;

						GpuShadowInstance inst = {};
						inst.row0[0] = 1.0f; inst.row1[1] = 1.0f; inst.row2[2] = 1.0f;
						inst.info[0] = kFlagSkinned;
						inst.info[1] = diffSlot;
						inst.info[2] = partBoneBase;

						const UInt32 globalInstIdx = instBase + (UInt32)sShadowInstScratch.size();
						sShadowInstScratch.push_back(inst);
						sShadowIndBuckets[bucket].push_back({ pm->indexCount, 1u, pm->firstIndex, (SInt32)pm->vertexOffset, globalInstIdx });
					}
					sPendingShadowSkins.emplace_back(skin, newCached);
					claimedStat++;
					skinnedStat++;
				}
			}

			for (auto it = sShadowKeepScratch.rbegin(); it != sShadowKeepScratch.rend(); ++it)
				pass->GeometryList.push(*it);
		};

		processPass(0, opaquePass,  false, false);
		processPass(1, alphaPass,   true,  false);
		processPass(2, skinnedPass, false, true);

		UINT bucketOffset[4] = {};
		UINT bucketCount[4]  = {};
		UINT totalCmds = 0u;
		for (int b = 0; b < 4; b++) {
			bucketOffset[b] = sShadowIndCursor + totalCmds;
			bucketCount[b]  = (UINT)sShadowIndBuckets[b].size();
			totalCmds += bucketCount[b];
		}

		if (totalCmds > 0u && sShadowIndCursor + totalCmds <= kMaxShadowInstances) {
			ID3D9NvrExt* ext = DxvkCompute::Extension();
			sShadowIndPackScratch.clear();
			if (sShadowIndPackScratch.capacity() < totalCmds) sShadowIndPackScratch.reserve(totalCmds);
			for (int b = 0; b < 4; b++) {
				if (!sShadowIndBuckets[b].empty())
					sShadowIndPackScratch.insert(sShadowIndPackScratch.end(), sShadowIndBuckets[b].begin(), sShadowIndBuckets[b].end());
			}

			bool uploadOk = UploadBufferChunked(ext, sShadowInstBuf,
				instBase * (UINT)sizeof(GpuShadowInstance),
				sShadowInstScratch.data(),
				(UINT)(sShadowInstScratch.size() * sizeof(GpuShadowInstance)));
			if (uploadOk && !sShadowBoneScratch.empty()) {
				uploadOk = UploadBufferChunked(ext, sShadowBoneBuf,
					boneBase * 12u * (UINT)sizeof(float),
					sShadowBoneScratch.data(),
					(UINT)(sShadowBoneScratch.size() * sizeof(float)));
			}
			if (uploadOk) {
				uploadOk = UploadBufferChunked(ext, sShadowIndBuf,
					sShadowIndCursor * (UINT)sizeof(DrawIndexedIndirectCmd),
					sShadowIndPackScratch.data(),
					totalCmds * (UINT)sizeof(DrawIndexedIndirectCmd));
			}

			if (uploadOk) {
				sShadowInstCursor += (UInt32)sShadowInstScratch.size();
				sShadowBoneCursor += (UInt32)(sShadowBoneScratch.size() / 12u);
				sShadowIndCursor  += totalCmds;
				for (const auto& kv : sPendingShadowSkins)
					sFrameShadowSkinCache.InsertOrAssign(kv.first, kv.second);

				ShadowPushData sunPc = {};
				CubeShadowPushData cubePc = {};
				const void* pushPtr = nullptr;
				UINT pushSize = 0u;
				if (!isCube) {
					for (int c = 0; c < 4; c++) {
						sunPc.vpRows[c][0] = lightVP.m[0][c];
						sunPc.vpRows[c][1] = lightVP.m[1][c];
						sunPc.vpRows[c][2] = lightVP.m[2][c];
						sunPc.vpRows[c][3] = lightVP.m[3][c];
					}
					sunPc.meta[0] = sShadowInstCursor;
					sunPc.meta[1] = kMaxVertices;
					pushPtr = &sunPc;
					pushSize = sizeof(sunPc);
				} else {
					for (int c = 0; c < 4; c++) {
						cubePc.vpRows[c][0] = lightVP.m[0][c];
						cubePc.vpRows[c][1] = lightVP.m[1][c];
						cubePc.vpRows[c][2] = lightVP.m[2][c];
						cubePc.vpRows[c][3] = lightVP.m[3][c];
					}
					cubePc.lightPosRange[0] = eyeRel.x;
					cubePc.lightPosRange[1] = eyeRel.y;
					cubePc.lightPosRange[2] = eyeRel.z;
					cubePc.lightPosRange[3] = 1.0f / (std::max)(cubeRange, 1.0e-4f);
					cubePc.meta[0] = sShadowInstCursor;
					pushPtr = &cubePc;
					pushSize = sizeof(cubePc);
				}

				NVR_EXT_DEPTH_STENCIL dsDesc = {};
				dsDesc.pResource        = ds.ptr;
				dsDesc.DepthTest        = TRUE;
				dsDesc.DepthWrite       = TRUE;
				dsDesc.DepthCompare     = NVR_EXT_COMPARE_LESS_EQUAL;
				dsDesc.StencilReadMask  = 0xFFu;
				dsDesc.StencilWriteMask = 0xFFu;

				NVR_EXT_BINDLESS_DRAW_DESC drawDesc = {};
				drawDesc.TargetCount        = 1u;
				drawDesc.Targets[0]         = { rt0.ptr, 0, 0, FALSE };
				drawDesc.pDepthStencil      = &dsDesc;
				drawDesc.ViewportX          = (INT)vp.X;
				drawDesc.ViewportY          = (INT)vp.Y;
				drawDesc.ViewportWidth      = vp.Width;
				drawDesc.ViewportHeight     = vp.Height;
				drawDesc.Multisample        = (d0.MultiSampleType != D3DMULTISAMPLE_NONE) ? TRUE : FALSE;
				drawDesc.StorageBufferCount = 3u;
				drawDesc.pStorageBuffers[0] = sShadowInstBuf;
				drawDesc.pStorageBuffers[1] = sVertexBuf;
				drawDesc.pStorageBuffers[2] = sShadowBoneBuf;
				drawDesc.pIndexBuffer       = sIndexBuf;
				drawDesc.pIndirectArgs      = sShadowIndBuf;
				drawDesc.IndirectStride     = sizeof(DrawIndexedIndirectCmd);
				drawDesc.pCountBuffer       = nullptr;
				drawDesc.pPushData          = pushPtr;
				drawDesc.PushDataSize       = pushSize;

				bool anyDrawn = false;
				bool allBucketsOk = true;
				for (int b = 0; b < 4; b++) {
					if (bucketCount[b] == 0u) continue;
					drawDesc.pPipeline      = (b < 2) ? opaquePipe : alphaPipe;
					// RH cube faces negate clip.x vs FNV's LH world, flipping Vulkan winding: CULL_FRONT keeps lamp-facing front faces.
					drawDesc.CullMode       = (b & 1) ? NVR_EXT_CULL_NONE : (isCube ? NVR_EXT_CULL_FRONT : NVR_EXT_CULL_BACK);
					drawDesc.IndirectOffset = bucketOffset[b] * (UINT)sizeof(DrawIndexedIndirectCmd);
					drawDesc.MaxDrawCount   = bucketCount[b];
					const HRESULT hrDraw = sBindless->DrawBindlessIndirectCount(&drawDesc);
					if (FAILED(hrDraw)) {
						allBucketsOk = false;
						static bool sWarnedShadowDraw = false;
						if (!sWarnedShadowDraw) {
							sWarnedShadowDraw = true;
							Logger::Log("[WARNING] GpuDrivenWorld: shadow DrawBindlessIndirectCount failed (hr=0x%08lX)", hrDraw);
						}
					} else {
						anyDrawn = true;
					}
				}
				if (!anyDrawn || !allBucketsOk) restoreShadowPasses();
			} else {
				restoreShadowPasses();
				static bool sWarnedShadowUpload = false;
				if (!sWarnedShadowUpload) {
					sWarnedShadowUpload = true;
					Logger::Log("[WARNING] GpuDrivenWorld: shadow buffer upload failed");
				}
			}
		} else if (totalCmds > 0u) {
			restoreShadowPasses();
			static bool sWarnedShadowCap = false;
			if (!sWarnedShadowCap) {
				sWarnedShadowCap = true;
				Logger::Log("[WARNING] GpuDrivenWorld: shadow indirect capacity reached (%u + %u > %u), falling back to D3D9",
					sShadowIndCursor, totalCmds, kMaxShadowInstances);
			}
		}

		if (wantOuterSun && sShadowInstCursor < kMaxShadowInstances && sShadowIndCursor < kMaxShadowInstances) {
			ID3D9NvrExtBuffer* outerVB = OuterRingLod::GetVertexBuffer();
			ID3D9NvrExtBuffer* outerIB = OuterRingLod::GetIndexBuffer();
			const UInt32 outerInstBase = sShadowInstCursor;
			const UInt32 outerIndBase  = sShadowIndCursor;
			const UInt32 remain = (std::min)(kMaxShadowInstances - outerInstBase, kMaxShadowInstances - outerIndBase);
			float vpRows[4][4];
			for (int c = 0; c < 4; c++) {
				vpRows[c][0] = lightVP.m[0][c];
				vpRows[c][1] = lightVP.m[1][c];
				vpRows[c][2] = lightVP.m[2][c];
				vpRows[c][3] = lightVP.m[3][c];
			}
			sShadowInstScratch.clear();
			for (auto& b : sShadowIndBuckets) b.clear();
			const float effMinRadius = (std::max)(sunMinRadius, (sunCascadeIdx >= 3) ? 24.0f : 8.0f);
			OuterRingLod::BuildSunShadowInstances(cam, vpRows, effMinRadius, twoSided, landDrop,
				outerInstBase, remain, sShadowInstScratch, sShadowIndBuckets, sunCascadeIdx);

			UINT outerBucketOffset[4] = {};
			UINT outerBucketCount[4]  = {};
			UINT outerCmds = 0u;
			for (int b = 0; b < 4; b++) {
				outerBucketOffset[b] = outerIndBase + outerCmds;
				outerBucketCount[b]  = (UINT)sShadowIndBuckets[b].size();
				outerCmds += outerBucketCount[b];
			}
			if (outerCmds > 0u && outerIndBase + outerCmds <= kMaxShadowInstances) {
				ID3D9NvrExt* ext = DxvkCompute::Extension();
				sShadowIndPackScratch.clear();
				if (sShadowIndPackScratch.capacity() < outerCmds) sShadowIndPackScratch.reserve(outerCmds);
				for (int b = 0; b < 4; b++) {
					if (!sShadowIndBuckets[b].empty())
						sShadowIndPackScratch.insert(sShadowIndPackScratch.end(), sShadowIndBuckets[b].begin(), sShadowIndBuckets[b].end());
				}
				bool upOk = UploadBufferChunked(ext, sShadowInstBuf,
					outerInstBase * (UINT)sizeof(GpuShadowInstance),
					sShadowInstScratch.data(),
					(UINT)(sShadowInstScratch.size() * sizeof(GpuShadowInstance)));
				if (upOk) {
					upOk = UploadBufferChunked(ext, sShadowIndBuf,
						outerIndBase * (UINT)sizeof(DrawIndexedIndirectCmd),
						sShadowIndPackScratch.data(),
						outerCmds * (UINT)sizeof(DrawIndexedIndirectCmd));
				}
				if (upOk && sOuterShadowOpaquePipe && sOuterShadowAlphaPipe) {
					sShadowInstCursor += (UInt32)sShadowInstScratch.size();
					sShadowIndCursor  += outerCmds;
					claimedStat += outerCmds;

					ShadowPushData outerPc = {};
					std::memcpy(outerPc.vpRows, vpRows, sizeof(vpRows));
					outerPc.meta[0] = sShadowInstCursor;
					outerPc.meta[1] = (UInt32)(outerVB->GetSize() / 32ull);

					NVR_EXT_DEPTH_STENCIL odsDesc = {};
					odsDesc.pResource        = ds.ptr;
					odsDesc.DepthTest        = TRUE;
					odsDesc.DepthWrite       = TRUE;
					odsDesc.DepthCompare     = NVR_EXT_COMPARE_LESS_EQUAL;
					odsDesc.StencilReadMask  = 0xFFu;
					odsDesc.StencilWriteMask = 0xFFu;

					NVR_EXT_BINDLESS_DRAW_DESC odrawDesc = {};
					odrawDesc.TargetCount        = 1u;
					odrawDesc.Targets[0]         = { rt0.ptr, 0, 0, FALSE };
					odrawDesc.pDepthStencil      = &odsDesc;
					odrawDesc.ViewportX          = (INT)vp.X;
					odrawDesc.ViewportY          = (INT)vp.Y;
					odrawDesc.ViewportWidth      = vp.Width;
					odrawDesc.ViewportHeight     = vp.Height;
					odrawDesc.Multisample        = (d0.MultiSampleType != D3DMULTISAMPLE_NONE) ? TRUE : FALSE;
					odrawDesc.StorageBufferCount = 3u;
					odrawDesc.pStorageBuffers[0] = sShadowInstBuf;
					odrawDesc.pStorageBuffers[1] = outerVB;
					odrawDesc.pStorageBuffers[2] = sShadowBoneBuf;
					odrawDesc.pIndexBuffer       = outerIB;
					odrawDesc.pIndirectArgs      = sShadowIndBuf;
					odrawDesc.IndirectStride     = sizeof(DrawIndexedIndirectCmd);
					odrawDesc.pCountBuffer       = nullptr;
					odrawDesc.pPushData          = &outerPc;
					odrawDesc.PushDataSize       = sizeof(outerPc);

					for (int b = 0; b < 4; b++) {
						if (outerBucketCount[b] == 0u) continue;
						odrawDesc.pPipeline      = (b < 2) ? sOuterShadowOpaquePipe : sOuterShadowAlphaPipe;
						odrawDesc.CullMode       = (b & 1) ? NVR_EXT_CULL_NONE : NVR_EXT_CULL_BACK;
						odrawDesc.IndirectOffset = outerBucketOffset[b] * (UINT)sizeof(DrawIndexedIndirectCmd);
						odrawDesc.MaxDrawCount   = outerBucketCount[b];
						const HRESULT hrOuterDraw = sBindless->DrawBindlessIndirectCount(&odrawDesc);
						if (FAILED(hrOuterDraw)) {
							static bool sWarnedOuterShadowDraw = false;
							if (!sWarnedOuterShadowDraw) {
								sWarnedOuterShadowDraw = true;
								Logger::Log("[WARNING] GpuDrivenWorld: outer shadow DrawBindlessIndirectCount failed (hr=0x%08lX)", hrOuterDraw);
							}
						}
					}
				}
			}
		}

		if (wantRing0Sun) {
			ID3D9NvrExt* ext = DxvkCompute::Extension();
			auto flushSlot = [&](uint32_t slotIdx, const Ring0World::RawInstance& raw) -> bool {
				return sRing0InstBuf && SUCCEEDED(ext->UpdateBuffer(sRing0InstBuf, slotIdx * (UINT)sizeof(GpuWorldInstance), (UINT)sizeof(GpuWorldInstance), raw.data));
			};
			Ring0World::FlushDirtySlots(flushSlot);

			double r0Anchor[3] = {};
			Ring0World::GetAnchor(r0Anchor);
			const UINT r0HighWater = Ring0World::HighWaterSlots();
			float vpRows[4][4];
			for (int c = 0; c < 4; c++) {
				vpRows[c][0] = lightVP.m[0][c];
				vpRows[c][1] = lightVP.m[1][c];
				vpRows[c][2] = lightVP.m[2][c];
				vpRows[c][3] = lightVP.m[3][c];
			}
			const float pL[4] = { vpRows[3][0] + vpRows[0][0], vpRows[3][1] + vpRows[0][1], vpRows[3][2] + vpRows[0][2], vpRows[3][3] + vpRows[0][3] };
			const float pR[4] = { vpRows[3][0] - vpRows[0][0], vpRows[3][1] - vpRows[0][1], vpRows[3][2] - vpRows[0][2], vpRows[3][3] - vpRows[0][3] };
			const float pB[4] = { vpRows[3][0] + vpRows[1][0], vpRows[3][1] + vpRows[1][1], vpRows[3][2] + vpRows[1][2], vpRows[3][3] + vpRows[1][3] };
			const float pT[4] = { vpRows[3][0] - vpRows[1][0], vpRows[3][1] - vpRows[1][1], vpRows[3][2] - vpRows[1][2], vpRows[3][3] - vpRows[1][3] };
			const float pF[4] = { vpRows[3][0] - vpRows[2][0], vpRows[3][1] - vpRows[2][1], vpRows[3][2] - vpRows[2][2], vpRows[3][3] - vpRows[2][3] };

			Ring0ShadowCullFrame cf = {};
			NormalizePlane(pL, cf.frustumPlanes[0]);
			NormalizePlane(pR, cf.frustumPlanes[1]);
			NormalizePlane(pB, cf.frustumPlanes[2]);
			NormalizePlane(pT, cf.frustumPlanes[3]);
			NormalizePlane(pF, cf.frustumPlanes[4]);
			cf.anchorDelta[0] = (float)(cam[0] - r0Anchor[0]);
			cf.anchorDelta[1] = (float)(cam[1] - r0Anchor[1]);
			cf.anchorDelta[2] = (float)(cam[2] - r0Anchor[2]);
			cf.anchorDelta[3] = sunMinRadius;
			cf.params[0] = r0HighWater;
			cf.params[1] = Ring0World::kMaxRing0Instances;
			cf.params[2] = twoSided ? 1u : 0u;
			cf.params[3] = allowRing0Alpha ? 1u : 0u;

			const UInt32 zeros4[4] = {};
			if (ext && sRing0ShadowFrameBuf && sRing0ShadowCountBuf && sRing0ShadowCullPipe &&
				UploadBufferChunked(ext, sRing0ShadowFrameBuf, 0u, &cf, sizeof(cf)) &&
				UploadBufferChunked(ext, sRing0ShadowCountBuf, 0u, zeros4, sizeof(zeros4))) {
				const NVR_EXT_RESOURCE_BINDING r0ShB[] = {
					{ 0, NVR_EXT_BIND_STORAGE_BUFFER, sRing0ShadowFrameBuf, 0, 0, 0, FALSE },
					{ 1, NVR_EXT_BIND_STORAGE_BUFFER, sRing0InstBuf,        0, 0, 0, FALSE },
					{ 2, NVR_EXT_BIND_STORAGE_BUFFER, sRing0ShadowIndBuf,   0, 0, 0, FALSE },
					{ 3, NVR_EXT_BIND_STORAGE_BUFFER, sRing0ShadowCountBuf, 0, 0, 0, FALSE },
				};
				NVR_EXT_DISPATCH_DESC dd = {};
				dd.pPipeline    = sRing0ShadowCullPipe;
				dd.BindingCount = _countof(r0ShB);
				dd.pBindings    = r0ShB;
				dd.GroupsX      = (r0HighWater + 63u) / 64u;
				dd.GroupsY      = 1u;
				dd.GroupsZ      = 1u;
				if (SUCCEEDED(ext->Dispatch(&dd))) {
					ShadowRing0Push pc = {};
					std::memcpy(pc.vpRows, vpRows, sizeof(vpRows));
					pc.anchorDelta[0] = cf.anchorDelta[0];
					pc.anchorDelta[1] = cf.anchorDelta[1];
					pc.anchorDelta[2] = cf.anchorDelta[2];
					pc.meta[0] = r0HighWater;
					pc.meta[1] = kMaxVertices;

					NVR_EXT_DEPTH_STENCIL r0ds = {};
					r0ds.pResource        = ds.ptr;
					r0ds.DepthTest        = TRUE;
					r0ds.DepthWrite       = TRUE;
					r0ds.DepthCompare     = NVR_EXT_COMPARE_LESS_EQUAL;
					r0ds.StencilReadMask  = 0xFFu;
					r0ds.StencilWriteMask = 0xFFu;

					NVR_EXT_BINDLESS_DRAW_DESC r0dd = {};
					r0dd.TargetCount        = 1u;
					r0dd.Targets[0]         = { rt0.ptr, 0, 0, FALSE };
					r0dd.pDepthStencil      = &r0ds;
					r0dd.ViewportX          = (INT)vp.X;
					r0dd.ViewportY          = (INT)vp.Y;
					r0dd.ViewportWidth      = vp.Width;
					r0dd.ViewportHeight     = vp.Height;
					r0dd.Multisample        = (d0.MultiSampleType != D3DMULTISAMPLE_NONE) ? TRUE : FALSE;
					r0dd.StorageBufferCount = 2u;
					r0dd.pStorageBuffers[0] = sRing0InstBuf;
					r0dd.pStorageBuffers[1] = sVertexBuf;
					r0dd.pIndexBuffer       = sIndexBuf;
					r0dd.pIndirectArgs      = sRing0ShadowIndBuf;
					r0dd.IndirectStride     = sizeof(DrawIndexedIndirectCmd);
					r0dd.pCountBuffer       = sRing0ShadowCountBuf;
					r0dd.MaxDrawCount       = r0HighWater;
					r0dd.pPushData          = &pc;
					r0dd.PushDataSize       = sizeof(pc);

					uint8_t r0ShMainMask = 0xFu, r0ShMask = 0xFu;
					Ring0World::GetBucketMasks(r0ShMainMask, r0ShMask);
					(void)r0ShMainMask;
					for (int b = 0; b < 4; b++) {
						if (b >= 2 && !allowRing0Alpha) continue;
						if ((r0ShMask & (1u << b)) == 0u) continue;
						r0dd.pPipeline      = (b < 2) ? sRing0ShadowOpaquePipe : sRing0ShadowAlphaPipe;
						r0dd.CullMode       = (b & 1) ? NVR_EXT_CULL_NONE : NVR_EXT_CULL_BACK;
						r0dd.IndirectOffset = (UINT)b * Ring0World::kMaxRing0Instances * (UINT)sizeof(DrawIndexedIndirectCmd);
						r0dd.CountOffset    = (UINT)b * 4u;
						const HRESULT hrR0Sh = sBindless->DrawBindlessIndirectCount(&r0dd);
						if (FAILED(hrR0Sh)) {
							static bool sWarnedR0Sh = false;
							if (!sWarnedR0Sh) {
								sWarnedR0Sh = true;
								Logger::Log("[WARNING] GpuDrivenWorld: Ring-0 shadow DrawBindlessIndirectCount failed (hr=0x%08lX)", hrR0Sh);
							}
						}
					}
					sRing0ShadowCascades++;
				}
			}
		}

		LARGE_INTEGER t1;
		QueryPerformanceCounter(&t1);
		const float ms = sQpcInvMs > 0.0 ? (float)((double)(t1.QuadPart - t0.QuadPart) * sQpcInvMs) : 0.0f;
		if (!isCube) {
			sShadowMs += ms;
			sShadowMsSum += ms;
			sShadowCascades++;
			Stats.shadowClaimed  = sShadowClaimed;
			Stats.shadowSkinned  = sShadowSkinned;
			Stats.shadowFallback = sShadowFallback;
			Stats.shadowCascades = sShadowCascades;
			Stats.shadowMs       = sShadowMs;
			Stats.ring0ShadowCascades = sRing0ShadowCascades;
			Stats.ring0ShadowSkipped  = sRing0ShadowSkipped;
		} else {
			sCubeMs += ms;
			sCubeMsSum += ms;
			sCubeFaces++;
			Stats.cubeClaimed  = sCubeClaimed;
			Stats.cubeSkinned  = sCubeSkinned;
			Stats.cubeFallback = sCubeFallback;
			Stats.cubeFaces    = sCubeFaces;
			Stats.cubeMs       = sCubeMs;
		}
		Stats.cachedMeshes = (unsigned)sMeshCache.size();
		Stats.textureSlots = sTextureSlots;
		Stats.texRegCalls  = sTexRegCalls;
		Stats.texCacheHits = sTexCacheHits;
	}
} // anonymous namespace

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
	int sunCascadeIdx,
	float sunMinRadius,
	bool includeRing0Static,
	bool allowRing0Alpha) {
	static const D3DXVECTOR3 kZero(0.0f, 0.0f, 0.0f);
	RenderShadowPassInternal(dev, lightVP, vp, opaquePass, alphaPass, skinnedPass,
		twoSided, skinnedAlphaTest, landDrop, &landSet, false, kZero, 0.0f, false,
		sunCascadeIdx, sunMinRadius, includeRing0Static, allowRing0Alpha);
}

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
	bool minBlend) {
	RenderShadowPassInternal(dev, faceVP, vp, opaquePass, alphaPass, skinnedPass,
		twoSided, skinnedAlphaTest, 0.0f, nullptr, true, eyeRel, cubeRange, minBlend);
}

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
	bool leanMode) {
	if (!sWanted || !dev || !TheRenderManager || !psConsts) return;
	const bool wantOuterRefl = sWanted && TheShaderManager && TheShaderManager->GameState.isExterior &&
		OuterRingLod::HasRenderableData() && OuterRingLod::GetVertexBuffer() && OuterRingLod::GetIndexBuffer();
	if (!wantOuterRefl &&
		(!opaquePass || opaquePass->GeometryList.empty()) &&
		(!alphaPass || alphaPass->GeometryList.empty()) &&
		(!skinnedPass || skinnedPass->GeometryList.empty())) {
		return;
	}
	if (!EnsureInitialized() || !sReflCubeReady || !vp.Width || !vp.Height) return;
	if (!sReflCubeOpaquePipe || !sReflCubeAlphaPipe || !sReflCubeParamsBuf) return;

	ComPtr<IDirect3DSurface9> rt0, ds;
	if (FAILED(dev->GetRenderTarget(0, &rt0.ptr)) || !rt0.ptr) return;
	if (FAILED(dev->GetDepthStencilSurface(&ds.ptr)) || !ds.ptr) return;
	D3DSURFACE_DESC d0 = {};
	if (FAILED(rt0.ptr->GetDesc(&d0))) return;

	static GpuTimer gdwReflCubeTimer("  GDW: refl cube");
	GpuProfileScope gdwReflCubeGpu(gdwReflCubeTimer, dev);

	const double cam[3] = {
		TheRenderManager->CameraPosition.x,
		TheRenderManager->CameraPosition.y,
		TheRenderManager->CameraPosition.z
	};
	const UInt32 instBase = sShadowInstCursor;
	const UInt32 boneBase = sShadowBoneCursor;

	sShadowInstScratch.clear();
	sShadowBoneScratch.clear();
	sPendingShadowSkins.clear();
	for (auto& b : sShadowIndBuckets) b.clear();

	UInt32 claimedCount = 0u;
	UInt32 fallbackCount = 0u;
	UInt32 fbVt = 0u, fbSkin = 0u, fbNoPpl = 0u, fbTex = 0u, fbMesh = 0u, fbCap = 0u;
	UInt32 reflBudgetMeshes = 0u;
	UInt32 reflBudgetBytes = 0u;
	const float vpHalfW = (float)vp.Width * 0.5f;

	for (int i = 0; i < 3; i++) sShadowOrigScratch[i].clear();
	auto restoreReflPasses = [&]() {
		RenderPass* passes[3] = { opaquePass, alphaPass, skinnedPass };
		for (int i = 0; i < 3; i++) {
			if (!passes[i] || sShadowOrigScratch[i].empty()) continue;
			while (!passes[i]->GeometryList.empty()) passes[i]->GeometryList.pop();
			for (auto it = sShadowOrigScratch[i].rbegin(); it != sShadowOrigScratch[i].rend(); ++it)
				passes[i]->GeometryList.push(*it);
		}
	};

	auto processPass = [&](int passSlot, RenderPass* pass, bool forceAlpha, bool expectSkinned) {
		if (!pass || pass->GeometryList.empty()) return;
		auto& origList = sShadowOrigScratch[passSlot];
		origList.clear();
		sShadowKeepScratch.clear();
		while (!pass->GeometryList.empty()) {
			NiGeometry* g = pass->GeometryList.top();
			pass->GeometryList.pop();
			if (g) origList.push_back(g);
		}

		for (NiGeometry* g : origList) {
			const BSShaderProperty* preShade = (const BSShaderProperty*)g->propertyState.m_spShadeProperty;
			const bool isLandscape = preShade && (preShade->ulFlags[0] & BSShaderProperty::Landscape) != 0u;
			const NiBound* gb = g->GetWorldBound();
			float distSq = 0.0f;
			bool hasDist = false;
			if (leanMode && !isLandscape && gb && gb->Radius > 0.0f) {
				const float dx = gb->Center.x - (float)cam[0];
				const float dy = gb->Center.y - (float)cam[1];
				const float dz = gb->Center.z - (float)cam[2];
				distSq = dx * dx + dy * dy + dz * dz;
				hasDist = distSq > 128.0f * 128.0f;
				if (hasDist && gb->Radius * vpHalfW < 2.0f * sqrtf(distSq)) continue;
			}
			auto pushFallback = [&](UInt32& reasonCount, bool allowLeanDrop = true) {
				if (allowLeanDrop && leanMode && !isLandscape && hasDist && gb->Radius * vpHalfW < 4.5f * sqrtf(distSq)) return;
				sShadowKeepScratch.push_back(g);
				fallbackCount++;
				reasonCount++;
			};

			const UInt32 vt = *(const UInt32*)g;
			if (vt != kVtblTriShape && vt != kVtblTriStrips) {
				pushFallback(fbVt);
				continue;
			}
			const NiGeometryData* gd = g->geomData;
			const UInt32 dvt = gd ? *(const UInt32*)gd : 0u;
			if (dvt != kVtblTriShapeData && dvt != kVtblTriStripsData) {
				pushFallback(fbVt);
				continue;
			}

			NiSkinInstance* skin = g->skinInstance;
			const bool isSkinned = (skin != nullptr);
			if (isSkinned != expectSkinned) {
				pushFallback(fbSkin);
				continue;
			}

			const BSShaderProperty* shade = preShade;
			const UInt32 shadeVt = shade ? *(const UInt32*)shade : 0u;
			if (!GpuWorldEligibility::IsClaimableShadowProp(shadeVt)) {
				pushFallback(fbNoPpl);
				continue;
			}
			const BSShaderPPLightingProperty* pp = (const BSShaderPPLightingProperty*)shade;
			NiSourceTexture* diffuseTex = pp->ppTextures[0] ? *pp->ppTextures[0] : nullptr;

			bool wantAlpha = false;
			if (forceAlpha) {
				wantAlpha = (diffuseTex != nullptr);
			} else if (isSkinned && skinnedAlphaTest) {
				const NiAlphaProperty* alpha = g->propertyState.m_spAlphaProperty;
				wantAlpha = alpha &&
					(alpha->flags & (NiAlphaProperty::ALPHA_BLEND_MASK | NiAlphaProperty::TEST_ENABLE_MASK)) != 0u &&
					diffuseTex != nullptr;
			}

			UINT diffSlot = 0u;
			if (diffuseTex) {
				const NiAlphaProperty* cbAlpha = g->propertyState.m_spAlphaProperty;
				const bool cbAlphaTest = wantAlpha && !isSkinned && cbAlpha &&
					(cbAlpha->flags & NiAlphaProperty::TEST_ENABLE_MASK) != 0u &&
					(cbAlpha->flags & NiAlphaProperty::ALPHA_BLEND_MASK) == 0u &&
					AlphaCoverageMips::IsFoliageTexture(diffuseTex, diffuseTex->ddsPath1, sInnerFrameSeq);
				bool okTex = false;
				if (cbAlphaTest) {
					const UInt16 fn = (UInt16)((cbAlpha->flags >> 10) & 7u);
					const float ref = (fn == 4u)
						? ((cbAlpha->alphaTestRef >= 255u) ? 1.01f : ((float)cbAlpha->alphaTestRef + 0.5f) / 255.0f)
						: ((float)cbAlpha->alphaTestRef / 255.0f);
					okTex = RegisterAlphaCoverageTexture(diffuseTex, ref, false, diffSlot);
				} else {
					okTex = RegisterSourceTexture(diffuseTex, diffSlot);
				}
				if (!okTex) {
					pushFallback(fbTex);
					continue;
				}
			}

			UINT glowSlot = 0u;
			if ((shade->ulFlags[0] & (BSShaderProperty::Hair | BSShaderProperty::FaceGen)) == 0u && shade->uiShaderIndex != 0xEu) {
				NiSourceTexture* glowTex = pp->ppTextures[2] ? *pp->ppTextures[2] : nullptr;
				bool emitLive = true;
				if (glowTex) {
					const NiMaterialProperty* mat = (const NiMaterialProperty*)g->propertyState.m_spMaterialProperty;
					if (mat) {
						const NiColor* extEmit = mat->pExternalEmittance;
						const NiColor baseEmit = (extEmit && (uintptr_t)extEmit > 0x10000u) ? *extEmit : mat->emit;
						const float mult = (mat->fEmitMult > 0.0f) ? (std::min)(mat->fEmitMult, 8.0f) : 0.0f;
						const float peak = (std::max)(baseEmit.r * mult, (std::max)(baseEmit.g * mult, baseEmit.b * mult));
						const float scale = (std::max)(peak, 1.0f);
						const float linPeak = powf((std::max)(peak, 0.0f) / scale, 2.2f) * scale;
						emitLive = (linPeak > 0.04f);
					}
				}
				if (glowTex && emitLive && !RegisterSourceTexture(glowTex, glowSlot)) {
					pushFallback(fbTex);
					continue;
				}
			}

			const bool hasVColor = (shade->ulFlags[1] & BSShaderProperty::Vertex_Colors) != 0u;
			const UInt32 vcolFlag = hasVColor ? kFlagHasVColor : 0u;

			const NiStencilProperty* stencil = (const NiStencilProperty*)g->propertyState.m_spStencilProperty;
			const bool drawBoth = stencil && stencil->GetDrawMode() == NiStencilProperty::DRAW_BOTH;
			const bool drawCw   = stencil && stencil->GetDrawMode() == NiStencilProperty::DRAW_CW;

			if (!isSkinned) {
				if (instBase + (UInt32)sShadowInstScratch.size() + 1u > kMaxShadowInstances) {
					pushFallback(fbCap);
					continue;
				}
				const bool allowCubeUpload = (sVertAlloc.used <= (kMaxVertices * 75u) / 100u);
				const bool hitReflBudget = !allowCubeUpload || (reflBudgetMeshes >= kMeshBudgetCount || reflBudgetBytes >= kMeshBudgetBytes);
				const CachedMesh* mesh = nullptr;
				{
					if (const CachedMesh* const* rit = sFrameShadowRigidCache.Find(gd->m_pkBuffData)) {
						mesh = *rit;
						if (mesh) mesh->lastUsedFrame = sInnerFrameSeq;
					} else {
						mesh = GetOrUploadMesh(gd->m_pkBuffData, false, 0u, 0u, reflBudgetMeshes, reflBudgetBytes, false, allowCubeUpload);
						sFrameShadowRigidCache.InsertOrAssign(gd->m_pkBuffData, mesh);
					}
				}
				if (!mesh) {
					pushFallback(fbMesh, !hitReflBudget);
					continue;
				}

				const NiTransform& xf = g->m_worldTransform;
				const float sc = xf.scale;
				const auto& r = xf.rot.data;
				const float det =
					r[0][0] * (r[1][1] * r[2][2] - r[1][2] * r[2][1]) -
					r[0][1] * (r[1][0] * r[2][2] - r[1][2] * r[2][0]) +
					r[0][2] * (r[1][0] * r[2][1] - r[1][1] * r[2][0]);
				const bool flipped = ((det * sc) < 0.0f) != drawCw;
				const int bucket = (wantAlpha ? 2 : 0) + ((twoSided || drawBoth || flipped) ? 1 : 0);

				GpuShadowInstance inst = {};
				inst.row0[0] = r[0][0] * sc; inst.row0[1] = r[0][1] * sc; inst.row0[2] = r[0][2] * sc;
				inst.row0[3] = (float)((double)xf.pos.x - cam[0]);
				inst.row1[0] = r[1][0] * sc; inst.row1[1] = r[1][1] * sc; inst.row1[2] = r[1][2] * sc;
				inst.row1[3] = (float)((double)xf.pos.y - cam[1]);
				inst.row2[0] = r[2][0] * sc; inst.row2[1] = r[2][1] * sc; inst.row2[2] = r[2][2] * sc;
				inst.row2[3] = (float)((double)xf.pos.z - cam[2]);
				inst.info[0] = vcolFlag;
				inst.info[1] = diffSlot;
				inst.info[3] = glowSlot;

				const UInt32 globalInstIdx = instBase + (UInt32)sShadowInstScratch.size();
				sShadowInstScratch.push_back(inst);
				sShadowIndBuckets[bucket].push_back({ mesh->indexCount, 1u, mesh->firstIndex, (SInt32)mesh->vertexOffset, globalInstIdx });
				claimedCount++;
			} else {
				const int bucket = (wantAlpha ? 2 : 0) + ((twoSided || drawBoth || drawCw) ? 1 : 0);
				if (const CachedShadowSkin* cachedSkin = sFrameShadowSkinCache.Find(skin)) {
					const CachedShadowSkin& cs = *cachedSkin;
					if (instBase + (UInt32)sShadowInstScratch.size() + cs.partCount > kMaxShadowInstances) {
						pushFallback(fbCap, false);
						continue;
					}
					for (UInt32 i = 0; i < cs.partCount; i++) {
						GpuShadowInstance inst = {};
						inst.row0[0] = 1.0f; inst.row1[1] = 1.0f; inst.row2[2] = 1.0f;
						inst.info[0] = kFlagSkinned | vcolFlag;
						inst.info[1] = diffSlot;
						inst.info[2] = cs.partBoneBase[i];
						inst.info[3] = glowSlot;
						const UInt32 globalInstIdx = instBase + (UInt32)sShadowInstScratch.size();
						sShadowInstScratch.push_back(inst);
						sShadowIndBuckets[bucket].push_back({ cs.meshes[i]->indexCount, 1u, cs.meshes[i]->firstIndex, (SInt32)cs.meshes[i]->vertexOffset, globalInstIdx });
					}
					claimedCount++;
					continue;
				}

				SkinnedPrep skinPrep;
				if (!PrepareSkinnedPartitions(skin, cam, false, skinPrep)) {
					if (!skinPrep.unrenderable) {
						pushFallback(fbSkin);
					}
					continue;
				}
				if (instBase + (UInt32)sShadowInstScratch.size() + skinPrep.partCount > kMaxShadowInstances ||
					boneBase + (UInt32)(sShadowBoneScratch.size() / 12u) + skinPrep.totalBones > kMaxShadowBones) {
					pushFallback(fbCap, false);
					continue;
				}
				const bool allowCubeSkinUpload = (sVertAlloc.used <= (kMaxVertices * 75u) / 100u);
				const bool hitSkinBudget = !allowCubeSkinUpload || (reflBudgetMeshes >= kMeshBudgetCount || reflBudgetBytes >= kMeshBudgetBytes);
				bool meshOk = true;
				for (UInt32 i = 0; i < skinPrep.partCount; i++) {
					const NiSkinPartition::Partition* part = skinPrep.parts[i];
					skinPrep.meshes[i] = GetOrUploadMesh(part->BuffData, true, part->Bones, part->BonesPerVertex ? part->BonesPerVertex : 4u, reflBudgetMeshes, reflBudgetBytes, false, allowCubeSkinUpload);
					if (!skinPrep.meshes[i]) { meshOk = false; break; }
				}
				if (!meshOk) {
					pushFallback(fbMesh, !hitSkinBudget);
					continue;
				}

				CachedShadowSkin newCached = {};
				newCached.partCount = skinPrep.partCount;
				for (UInt32 i = 0; i < skinPrep.partCount; i++) {
					const NiSkinPartition::Partition* part = skinPrep.parts[i];
					const CachedMesh* pm = skinPrep.meshes[i];
					const UInt32 partBoneBase = boneBase + (UInt32)(sShadowBoneScratch.size() / 12u);
					const size_t base = sShadowBoneScratch.size();
					sShadowBoneScratch.resize(base + (size_t)part->Bones * 12u);
					for (UInt32 b = 0; b < part->Bones; b++) {
						std::memcpy(&sShadowBoneScratch[base + (size_t)b * 12u], &sTmpSkinBones[(size_t)part->pBones[b] * 12u], 12u * sizeof(float));
					}

					newCached.meshes[i]       = pm;
					newCached.partBoneBase[i] = partBoneBase;

					GpuShadowInstance inst = {};
					inst.row0[0] = 1.0f; inst.row1[1] = 1.0f; inst.row2[2] = 1.0f;
					inst.info[0] = kFlagSkinned | vcolFlag;
					inst.info[1] = diffSlot;
					inst.info[2] = partBoneBase;
					inst.info[3] = glowSlot;

					const UInt32 globalInstIdx = instBase + (UInt32)sShadowInstScratch.size();
					sShadowInstScratch.push_back(inst);
					sShadowIndBuckets[bucket].push_back({ pm->indexCount, 1u, pm->firstIndex, (SInt32)pm->vertexOffset, globalInstIdx });
				}
				sPendingShadowSkins.emplace_back(skin, newCached);
				claimedCount++;
			}
		}

		for (auto it = sShadowKeepScratch.rbegin(); it != sShadowKeepScratch.rend(); ++it)
			pass->GeometryList.push(*it);
	};

	processPass(0, opaquePass,  false, false);
	processPass(1, alphaPass,   true,  false);
	processPass(2, skinnedPass, false, true);

	UINT bucketOffset[4] = {};
	UINT bucketCount[4]  = {};
	UINT totalCmds = 0u;
	for (int b = 0; b < 4; b++) {
		bucketOffset[b] = sShadowIndCursor + totalCmds;
		bucketCount[b]  = (UINT)sShadowIndBuckets[b].size();
		totalCmds += bucketCount[b];
	}

	ID3D9NvrExt* ext = DxvkCompute::Extension();
	const bool hasNearRefl = (totalCmds > 0u && sShadowIndCursor + totalCmds <= kMaxShadowInstances);
	bool reflParamsUploaded = false;
	if (hasNearRefl || wantOuterRefl) {
		reflParamsUploaded = SUCCEEDED(ext->UpdateBuffer(sReflCubeParamsBuf, 0u, 21u * 16u, psConsts));
	}

	if (hasNearRefl) {
		sShadowIndPackScratch.clear();
		if (sShadowIndPackScratch.capacity() < totalCmds) sShadowIndPackScratch.reserve(totalCmds);
		for (int b = 0; b < 4; b++) {
			if (!sShadowIndBuckets[b].empty())
				sShadowIndPackScratch.insert(sShadowIndPackScratch.end(), sShadowIndBuckets[b].begin(), sShadowIndBuckets[b].end());
		}

		bool uploadOk = reflParamsUploaded;
		if (uploadOk) {
			uploadOk = UploadBufferChunked(ext, sShadowInstBuf,
				instBase * (UINT)sizeof(GpuShadowInstance),
				sShadowInstScratch.data(),
				(UINT)(sShadowInstScratch.size() * sizeof(GpuShadowInstance)));
		}
		if (uploadOk && !sShadowBoneScratch.empty()) {
			uploadOk = UploadBufferChunked(ext, sShadowBoneBuf,
				boneBase * 12u * (UINT)sizeof(float),
				sShadowBoneScratch.data(),
				(UINT)(sShadowBoneScratch.size() * sizeof(float)));
		}
		if (uploadOk) {
			uploadOk = UploadBufferChunked(ext, sShadowIndBuf,
				sShadowIndCursor * (UINT)sizeof(DrawIndexedIndirectCmd),
				sShadowIndPackScratch.data(),
				totalCmds * (UINT)sizeof(DrawIndexedIndirectCmd));
		}

		if (uploadOk) {
			sShadowInstCursor += (UInt32)sShadowInstScratch.size();
			sShadowBoneCursor += (UInt32)(sShadowBoneScratch.size() / 12u);
			sShadowIndCursor  += totalCmds;
			for (const auto& kv : sPendingShadowSkins)
				sFrameShadowSkinCache.InsertOrAssign(kv.first, kv.second);

			ShadowPushData pc = {};
			for (int c = 0; c < 4; c++) {
				pc.vpRows[c][0] = faceVP.m[0][c];
				pc.vpRows[c][1] = faceVP.m[1][c];
				pc.vpRows[c][2] = faceVP.m[2][c];
				pc.vpRows[c][3] = faceVP.m[3][c];
			}
			pc.meta[0] = sShadowInstCursor;
			pc.meta[1] = kMaxVertices;

			NVR_EXT_DEPTH_STENCIL dsDesc = {};
			dsDesc.pResource        = ds.ptr;
			dsDesc.DepthTest        = TRUE;
			dsDesc.DepthWrite       = TRUE;
			dsDesc.DepthCompare     = NVR_EXT_COMPARE_LESS_EQUAL;
			dsDesc.StencilReadMask  = 0xFFu;
			dsDesc.StencilWriteMask = 0xFFu;

			NVR_EXT_BINDLESS_DRAW_DESC drawDesc = {};
			drawDesc.TargetCount        = 1u;
			drawDesc.Targets[0]         = { rt0.ptr, 0, 0, FALSE };
			drawDesc.pDepthStencil      = &dsDesc;
			drawDesc.ViewportX          = (INT)vp.X;
			drawDesc.ViewportY          = (INT)vp.Y;
			drawDesc.ViewportWidth      = vp.Width;
			drawDesc.ViewportHeight     = vp.Height;
			drawDesc.Multisample        = (d0.MultiSampleType != D3DMULTISAMPLE_NONE) ? TRUE : FALSE;
			drawDesc.StorageBufferCount = 4u;
			drawDesc.pStorageBuffers[0] = sShadowInstBuf;
			drawDesc.pStorageBuffers[1] = sVertexBuf;
			drawDesc.pStorageBuffers[2] = sShadowBoneBuf;
			drawDesc.pStorageBuffers[3] = sReflCubeParamsBuf;
			drawDesc.pIndexBuffer       = sIndexBuf;
			drawDesc.pIndirectArgs      = sShadowIndBuf;
			drawDesc.IndirectStride     = sizeof(DrawIndexedIndirectCmd);
			drawDesc.pCountBuffer       = nullptr;
			drawDesc.pPushData          = &pc;
			drawDesc.PushDataSize       = sizeof(pc);

			bool anyDrawn = false;
			bool allBucketsOk = true;
			for (int b = 0; b < 4; b++) {
				if (bucketCount[b] == 0u) continue;
				drawDesc.pPipeline      = (b < 2) ? sReflCubeOpaquePipe : sReflCubeAlphaPipe;
				drawDesc.CullMode       = (b & 1) ? NVR_EXT_CULL_NONE : NVR_EXT_CULL_BACK;
				drawDesc.IndirectOffset = bucketOffset[b] * (UINT)sizeof(DrawIndexedIndirectCmd);
				drawDesc.MaxDrawCount   = bucketCount[b];
				const HRESULT hrDraw = sBindless->DrawBindlessIndirectCount(&drawDesc);
				if (FAILED(hrDraw)) {
					allBucketsOk = false;
					static bool sWarnedReflDraw = false;
					if (!sWarnedReflDraw) {
						sWarnedReflDraw = true;
						Logger::Log("[WARNING] GpuDrivenWorld: ReflCube DrawBindlessIndirectCount failed (hr=0x%08lX)", hrDraw);
					}
				} else {
					anyDrawn = true;
				}
			}
			if (anyDrawn && allBucketsOk) {
				static bool sLoggedReflActive = false;
				if (!sLoggedReflActive) {
					sLoggedReflActive = true;
					Logger::Log("UNOFFICIAL GpuDrivenWorld: ReflCube pass active (claimed=%u fallback=%u cmds=%u | vt=%u skin=%u noPpl=%u tex=%u mesh=%u cap=%u)",
						claimedCount, fallbackCount, totalCmds, fbVt, fbSkin, fbNoPpl, fbTex, fbMesh, fbCap);
				}
			} else {
				restoreReflPasses();
			}
		} else {
			restoreReflPasses();
			static bool sWarnedReflUpload = false;
			if (!sWarnedReflUpload) {
				sWarnedReflUpload = true;
				Logger::Log("[WARNING] GpuDrivenWorld: ReflCube buffer upload failed");
			}
		}
	} else if (totalCmds > 0u) {
		restoreReflPasses();
	}

	if (wantOuterRefl && reflParamsUploaded && sShadowInstCursor < kMaxShadowInstances && sShadowIndCursor < kMaxShadowInstances) {
		ID3D9NvrExtBuffer* outerVB = OuterRingLod::GetVertexBuffer();
		ID3D9NvrExtBuffer* outerIB = OuterRingLod::GetIndexBuffer();
		const UInt32 outerInstBase = sShadowInstCursor;
		const UInt32 outerIndBase  = sShadowIndCursor;
		const UInt32 remain = (std::min)(kMaxShadowInstances - outerInstBase, kMaxShadowInstances - outerIndBase);
		float vpRows[4][4];
		for (int c = 0; c < 4; c++) {
			vpRows[c][0] = faceVP.m[0][c];
			vpRows[c][1] = faceVP.m[1][c];
			vpRows[c][2] = faceVP.m[2][c];
			vpRows[c][3] = faceVP.m[3][c];
		}
		sShadowInstScratch.clear();
		for (auto& b : sShadowIndBuckets) b.clear();
		OuterRingLod::BuildReflCubeInstances(cam, vpRows, twoSided, outerInstBase, remain, sShadowInstScratch, sShadowIndBuckets);

		UINT outerBucketOffset[4] = {};
		UINT outerBucketCount[4]  = {};
		UINT outerCmds = 0u;
		for (int b = 0; b < 4; b++) {
			outerBucketOffset[b] = outerIndBase + outerCmds;
			outerBucketCount[b]  = (UINT)sShadowIndBuckets[b].size();
			outerCmds += outerBucketCount[b];
		}
		if (outerCmds > 0u && outerIndBase + outerCmds <= kMaxShadowInstances) {
			sShadowIndPackScratch.clear();
			if (sShadowIndPackScratch.capacity() < outerCmds) sShadowIndPackScratch.reserve(outerCmds);
			for (int b = 0; b < 4; b++) {
				if (!sShadowIndBuckets[b].empty())
					sShadowIndPackScratch.insert(sShadowIndPackScratch.end(), sShadowIndBuckets[b].begin(), sShadowIndBuckets[b].end());
			}
			bool upOk = UploadBufferChunked(ext, sShadowInstBuf,
				outerInstBase * (UINT)sizeof(GpuShadowInstance),
				sShadowInstScratch.data(),
				(UINT)(sShadowInstScratch.size() * sizeof(GpuShadowInstance)));
			if (upOk) {
				upOk = UploadBufferChunked(ext, sShadowIndBuf,
					outerIndBase * (UINT)sizeof(DrawIndexedIndirectCmd),
					sShadowIndPackScratch.data(),
					outerCmds * (UINT)sizeof(DrawIndexedIndirectCmd));
			}
			if (upOk && sOuterReflCubeOpaquePipe && sOuterReflCubeAlphaPipe) {
				sShadowInstCursor += (UInt32)sShadowInstScratch.size();
				sShadowIndCursor  += outerCmds;
				claimedCount += outerCmds;

				ShadowPushData outerPc = {};
				std::memcpy(outerPc.vpRows, vpRows, sizeof(vpRows));
				outerPc.meta[0] = sShadowInstCursor;
				outerPc.meta[1] = (UInt32)(outerVB->GetSize() / 32ull);

				NVR_EXT_DEPTH_STENCIL odsDesc = {};
				odsDesc.pResource        = ds.ptr;
				odsDesc.DepthTest        = TRUE;
				odsDesc.DepthWrite       = TRUE;
				odsDesc.DepthCompare     = NVR_EXT_COMPARE_LESS_EQUAL;
				odsDesc.StencilReadMask  = 0xFFu;
				odsDesc.StencilWriteMask = 0xFFu;

				NVR_EXT_BINDLESS_DRAW_DESC odrawDesc = {};
				odrawDesc.TargetCount        = 1u;
				odrawDesc.Targets[0]         = { rt0.ptr, 0, 0, FALSE };
				odrawDesc.pDepthStencil      = &odsDesc;
				odrawDesc.ViewportX          = (INT)vp.X;
				odrawDesc.ViewportY          = (INT)vp.Y;
				odrawDesc.ViewportWidth      = vp.Width;
				odrawDesc.ViewportHeight     = vp.Height;
				odrawDesc.Multisample        = (d0.MultiSampleType != D3DMULTISAMPLE_NONE) ? TRUE : FALSE;
				odrawDesc.StorageBufferCount = 4u;
				odrawDesc.pStorageBuffers[0] = sShadowInstBuf;
				odrawDesc.pStorageBuffers[1] = outerVB;
				odrawDesc.pStorageBuffers[2] = sShadowBoneBuf;
				odrawDesc.pStorageBuffers[3] = sReflCubeParamsBuf;
				odrawDesc.pIndexBuffer       = outerIB;
				odrawDesc.pIndirectArgs      = sShadowIndBuf;
				odrawDesc.IndirectStride     = sizeof(DrawIndexedIndirectCmd);
				odrawDesc.pCountBuffer       = nullptr;
				odrawDesc.pPushData          = &outerPc;
				odrawDesc.PushDataSize       = sizeof(outerPc);

				for (int b = 0; b < 4; b++) {
					if (outerBucketCount[b] == 0u) continue;
					odrawDesc.pPipeline      = (b < 2) ? sOuterReflCubeOpaquePipe : sOuterReflCubeAlphaPipe;
					odrawDesc.CullMode       = (b & 1) ? NVR_EXT_CULL_NONE : NVR_EXT_CULL_BACK;
					odrawDesc.IndirectOffset = outerBucketOffset[b] * (UINT)sizeof(DrawIndexedIndirectCmd);
					odrawDesc.MaxDrawCount   = outerBucketCount[b];
					const HRESULT hrOuterRefl = sBindless->DrawBindlessIndirectCount(&odrawDesc);
					if (FAILED(hrOuterRefl)) {
						static bool sWarnedOuterReflDraw = false;
						if (!sWarnedOuterReflDraw) {
							sWarnedOuterReflDraw = true;
							Logger::Log("[WARNING] GpuDrivenWorld: outer ReflCube DrawBindlessIndirectCount failed (hr=0x%08lX)", hrOuterRefl);
						}
					}
				}
			}
		}
	}
}

bool HasGrass() {
	return sGrassActive;
}

bool AllGrassClaimed() {
	return sGrassAllClaimed;
}

bool WantCacheGrass(const NiGeometry* g) {
	if (!AllowGrassCache || !sWanted || !sReady || !g || !g->geomData || !g->geomData->m_pkBuffData)
		return false;
	if (!TheShaderManager || !TheShaderManager->GameState.isExterior || !TheShaderManager->Shaders.Grass || !TheShaderManager->Shaders.Grass->Enabled)
		return false;
	if (sGpuGrassWanted || NewGrass::S.Enabled || RtPathTrace::Replacing())
		return false;
	if (!EnsureGrassInitialized())
		return false;
	auto it = sGrassPatchCache.find(g);
	if (it == sGrassPatchCache.end())
		return true;
	const CachedGrassPatch& p = it->second;
	if (RtCore::GrassWanted() && (!p.hasCpuTufts || p.tuftOffset + p.tuftCount > sGrassTuftCpu.size()))
		return true;
	return p.geomData != g->geomData || p.buffData != g->geomData->m_pkBuffData ||
		p.vertCount != g->geomData->m_usVertices || p.templateMeshEpoch != sGrassMeshEpoch;
}

void OnGrassRemovedAll() {
	sClaimedGrassPasses.Clear();
	sGrassActive = false;
	sGrassAllClaimed = false;
	if (!sGrassPatchCache.empty()) ResetGrassTuftPool();
}

void NotifyGrassSetup(IDirect3DDevice9* dev, NiGeometry* g, const NiSourceTexture* diffuseTex, IDirect3DTexture9* normalTex, bool isStatic) {
	if (!dev || !WantCacheGrass(g)) return;
	if (NewGrass::LastVariant < '0' || NewGrass::LastVariant > '3') return;
	const NiTransform& xf = g->m_worldTransform;
	if (fabsf(xf.pos.x) + fabsf(xf.pos.y) + fabsf(xf.pos.z) > 0.5f || fabsf(xf.scale - 1.0f) > 1.0e-3f)
		return;
	const NiPoint4* srcInstData = nullptr;
	UInt32 tuftCount = 0u;
	UInt32 vertsPerTuft = NewGrass::GetModel(g).VertsPerModel;
	if (!TryReadTallGrassGroup(g, srcInstData, tuftCount)) {
		TallGrassShader* tgs = TallGrassShader::GetShader();
		if (!tgs || !tgs->pInstanceData || tgs->ucInstanceCount == 0u || tgs->ucInstanceCount > 228u)
			return;
		srcInstData = tgs->pInstanceData;
		tuftCount = (UInt32)tgs->ucInstanceCount;
		if (vertsPerTuft > 0u) {
			const UInt32 maxFromVerts = (UInt32)g->geomData->m_usVertices / vertsPerTuft;
			if (maxFromVerts > 0u && tuftCount > maxFromVerts) tuftCount = maxFromVerts;
		}
	}
	if (!srcInstData || tuftCount == 0u || tuftCount > 228u)
		return;

	float scaleMask[4] = {}, alphaParam[4] = {}, addlParams[4] = {};
	if (FAILED(dev->GetVertexShaderConstantF(2, scaleMask, 1)) ||
		FAILED(dev->GetVertexShaderConstantF(5, alphaParam, 1)) ||
		FAILED(dev->GetVertexShaderConstantF(7, addlParams, 1))) {
		return;
	}
	if (!(alphaParam[2] > 0.0f)) return;
	sGrassFadeStart = alphaParam[2];
	sGrassFadeRange = (std::max)(alphaParam[3], 1.0f);
	sGrassAddlX     = (addlParams[0] > 0.0f) ? addlParams[0] : 1.0f;

	const CachedMesh* tm = GetOrUploadGrassTemplateMesh(g->geomData);
	if (!tm) return;

	if (sGrassTuftAlloc.capacity != kMaxGrassTufts)
		sGrassTuftAlloc.Reset(kMaxGrassTufts);
	uint32_t dstTuftOffset = 0u;
	uint32_t allocCount = tuftCount;
	bool reuseSlot = false;
	auto existingIt = sGrassPatchCache.find(g);
	if (existingIt != sGrassPatchCache.end()) {
		const UInt32 prevAlloc = existingIt->second.allocTuftCount ? existingIt->second.allocTuftCount : existingIt->second.tuftCount;
		if (tuftCount <= prevAlloc) {
			dstTuftOffset = existingIt->second.tuftOffset;
			allocCount = prevAlloc;
			reuseSlot = true;
		} else {
			if (prevAlloc > 0u) sGrassTuftAlloc.Free(existingIt->second.tuftOffset, prevAlloc);
			sGrassPatchCache.erase(existingIt);
			sGrassTuftCursor = sGrassTuftAlloc.cursor;
		}
	}
	if (!reuseSlot) {
		if (!sGrassTuftAlloc.Alloc(tuftCount, dstTuftOffset)) {
			if (!sGrassActive && sGrassTuftAlloc.used > 0u) {
				ResetGrassTuftPool();
				if (!sGrassTuftAlloc.Alloc(tuftCount, dstTuftOffset))
					return;
			} else {
				return;
			}
		}
	}

	ID3D9NvrExt* ext = DxvkCompute::Extension();
	if (!UploadBufferChunked(ext, sGrassTuftBuf, dstTuftOffset * 16u, srcInstData, tuftCount * 16u)) {
		if (!reuseSlot) {
			sGrassTuftAlloc.Free(dstTuftOffset, tuftCount);
			sGrassTuftCursor = sGrassTuftAlloc.cursor;
		}
		return;
	}

	const NiAlphaProperty* alpha = g->propertyState.m_spAlphaProperty;
	const bool alphaTest = alpha && (alpha->flags & NiAlphaProperty::TEST_ENABLE_MASK) != 0u;
	const UInt16 alphaTestFunc = alphaTest ? (UInt16)((alpha->flags >> 10) & 7u) : 0u;
	const float alphaRef = alphaTest
		? ((alphaTestFunc == 4u)
			? ((alpha->alphaTestRef >= 255u) ? 1.01f : ((float)alpha->alphaTestRef + 0.5f) / 255.0f)
			: ((float)alpha->alphaTestRef / 255.0f))
		: 0.4f;
	const NiStencilProperty* stencil = (const NiStencilProperty*)g->propertyState.m_spStencilProperty;
	const bool twoSided = !stencil || stencil->GetDrawMode() == NiStencilProperty::DRAW_BOTH || stencil->GetDrawMode() == NiStencilProperty::DRAW_CCW_OR_BOTH;

	const float mx = (std::max)(fabsf(tm->bmin[0]), fabsf(tm->bmax[0]));
	const float my = (std::max)(fabsf(tm->bmin[1]), fabsf(tm->bmax[1]));
	const float mz = (std::max)(fabsf(tm->bmin[2]), fabsf(tm->bmax[2]));
	const float tuftRadius = sqrtf(mx * mx + my * my + mz * mz);

	CachedGrassPatch patch = {};
	patch.geomData        = g->geomData;
	patch.buffData        = g->geomData->m_pkBuffData;
	patch.vertCount       = g->geomData->m_usVertices;
	patch.firstIndex       = tm->firstIndex;
	patch.indexCount       = tm->indexCount;
	patch.vertexOffset     = tm->vertexOffset;
	patch.lod1FirstIndex   = tm->lod1FirstIndex;
	patch.lod1IndexCount   = tm->lod1IndexCount;
	patch.lod1VertexOffset = tm->lod1VertexOffset;
	patch.lod2FirstIndex   = tm->lod2FirstIndex;
	patch.lod2IndexCount   = tm->lod2IndexCount;
	patch.lod2VertexOffset = tm->lod2VertexOffset;
	patch.tuftOffset       = dstTuftOffset;
	patch.tuftCount        = tuftCount;
	patch.allocTuftCount   = allocCount;
	patch.tuftHash         = HashGrassTufts(srcInstData, tuftCount);
	patch.scaleMask[0]    = scaleMask[0];
	patch.scaleMask[1]    = scaleMask[1];
	patch.scaleMask[2]    = scaleMask[2];
	patch.tuftBoundRadius = tuftRadius;
	const float rawHeightSpan = tm->bmax[2] - tm->bmin[2];
	if (rawHeightSpan >= 1.5f) {
		patch.bminZ      = tm->bmin[2];
		patch.heightSpan = rawHeightSpan;
	} else {
		// Flat ground-hugging cards (clover/moss) skip root-to-tip darkening (hFrac -> 1.0)
		patch.bminZ      = tm->bmin[2] - 100.0f;
		patch.heightSpan = 12.0f;
	}
	patch.alphaRef        = alphaRef;
	ComputeGrassPatchBounds(srcInstData, tuftCount, tuftRadius, patch.center, patch.patchRadius);
	DWORD addrU = D3DTADDRESS_CLAMP, addrV = D3DTADDRESS_CLAMP;
	if (FAILED(dev->GetSamplerState(0, D3DSAMP_ADDRESSU, &addrU))) addrU = D3DTADDRESS_CLAMP;
	if (FAILED(dev->GetSamplerState(0, D3DSAMP_ADDRESSV, &addrV))) addrV = D3DTADDRESS_CLAMP;
	const UInt8 grassSmpIdx = ((addrU != D3DTADDRESS_WRAP) ? 1u : 0u) | ((addrV != D3DTADDRESS_WRAP) ? 2u : 0u);

	patch.variant         = (UInt8)(NewGrass::LastVariant - '0');
	patch.smpIdx          = grassSmpIdx;
	patch.isStatic        = isStatic;
	patch.twoSided        = twoSided;
	patch.hasVColor       = tm->hasTangent;
	patch.diffuseTex        = const_cast<NiSourceTexture*>(diffuseTex);
	patch.normalTex         = normalTex;
	patch.templateMesh      = const_cast<CachedMesh*>(tm);
	patch.templateMeshEpoch = sGrassMeshEpoch;
	patch.vertsPerTuft      = vertsPerTuft;
	patch.rawAlphaRef       = alphaTest ? (UInt32)alpha->alphaTestRef : 128u;
	if (RtCore::GrassWanted()) {
		const size_t need = (size_t)dstTuftOffset + (size_t)tuftCount;
		if (sGrassTuftCpu.size() < need) sGrassTuftCpu.resize(need);
		std::memcpy(sGrassTuftCpu.data() + dstTuftOffset, srcInstData, (size_t)tuftCount * sizeof(NiPoint4));
		patch.hasCpuTufts = true;
	} else {
		patch.hasCpuTufts = false;
	}

	patch.lastSeenFrame     = sInnerFrameSeq;
	// Smooth 300ms fade-in for mid-gameplay streamed chunks (skip during initial cell load / reset settle)
	patch.firstSeenMs       = (!reuseSlot && sFramesSinceReset > 15u) ? GetTickCount64() : 0ull;
	if (!reuseSlot) sGrassTuftCursor = sGrassTuftAlloc.cursor;
	sGrassPatchCache[g] = patch;

	static bool sLoggedFirstGrassPatch = false;
	if (!sLoggedFirstGrassPatch) {
		sLoggedFirstGrassPatch = true;
		const NiPoint4& t0 = srcInstData[0];
		float dist0 = -1.0f;
		if (TheRenderManager) {
			const float dx = t0.x - TheRenderManager->CameraPosition.x;
			const float dy = t0.y - TheRenderManager->CameraPosition.y;
			const float dz = t0.z - TheRenderManager->CameraPosition.z;
			dist0 = sqrtf(dx * dx + dy * dy + dz * dz);
		}
		Logger::Log("UNOFFICIAL GpuDrivenWorld: first grass patch cached (fade=%.1f+%.1f addl=%.2f scale=(%.2f,%.2f,%.2f) vc=%u ic=%u z=[%.1f,%.1f] r=%.1f tufts=%u t0=(%.1f,%.1f,%.1f,%.1f) d=%.1f var=%u twoSided=%d vcol=%d tex=%s)",
			sGrassFadeStart, sGrassFadeRange, sGrassAddlX, scaleMask[0], scaleMask[1], scaleMask[2],
			(unsigned)g->geomData->m_usVertices, tm->indexCount, tm->bmin[2], tm->bmax[2], tuftRadius,
			tuftCount, t0.x, t0.y, t0.z, t0.w, dist0, (unsigned)patch.variant, twoSided ? 1 : 0, patch.hasVColor ? 1 : 0,
			(diffuseTex && diffuseTex->ddsPath1) ? diffuseTex->ddsPath1 : "?");
	}
}

void RenderGrassShadows(IDirect3DDevice9* dev) {
	if (!sGrassActive || !sGrassReady || !sGrassShadowPipe || !GrassShadows::Enabled || !dev || !TheShaderManager || !TheShaderManager->GameState.isExterior)
		return;
	ShadowsExteriorEffect* shadows = TheShaderManager->Effects.ShadowsExteriors;
	if (!shadows || !shadows->Enabled || !shadows->ShadowAtlasSurface ||
		shadows->Settings.ShadowMaps.Mode != 3 || shadows->ShadowAtlasSurfaceMSAA ||
		!(shadows->Constants.ShadowFade.y > 0.0f) || shadows->Constants.ShadowFade.x >= 1.0f) {
		return;
	}
	if (!UploadGrassFrameAndBatches(false)) return;

	static GpuTimer gdwGrassShadowTimer("  GDW: grass shadows");
	GpuProfileScope gdwGrassShadowGpu(gdwGrassShadowTimer, dev);

	if (sQpcInvMs == 0.0) {
		LARGE_INTEGER freq;
		QueryPerformanceFrequency(&freq);
		sQpcInvMs = freq.QuadPart > 0 ? (1000.0 / (double)freq.QuadPart) : 0.0;
	}
	LARGE_INTEGER t0;
	QueryPerformanceCounter(&t0);

	ID3D9NvrExt* ext = DxvkCompute::Extension();
	ID3D9NvrExtBuffer* prevHizBuf = sDummyHizBuf;

	const UINT batchCount = (UINT)sGrassBatches.size();
	if (!batchCount || sGrassShadowInitCmds.size() != batchCount || !sGrassChunkCount || !sGrassChunkBuf) return;

	const NVR_EXT_RESOURCE_BINDING cullB[] = {
		{ 0, NVR_EXT_BIND_STORAGE_BUFFER, sGrassFrameBuf, 0, 0, 0, FALSE },
		{ 1, NVR_EXT_BIND_STORAGE_BUFFER, sGrassBatchBuf, 0, 0, 0, FALSE },
		{ 2, NVR_EXT_BIND_STORAGE_BUFFER, sGrassTuftBuf,  0, 0, 0, FALSE },
		{ 3, NVR_EXT_BIND_STORAGE_BUFFER, prevHizBuf,     0, 0, 0, FALSE },
		{ 4, NVR_EXT_BIND_STORAGE_BUFFER, sGrassVisBuf,   0, 0, 0, FALSE },
		{ 5, NVR_EXT_BIND_STORAGE_BUFFER, sGrassIndBuf,   0, 0, 0, FALSE },
		{ 6, NVR_EXT_BIND_STORAGE_BUFFER, sGrassCountBuf, 0, 0, 0, FALSE },
		{ 7, NVR_EXT_BIND_STORAGE_BUFFER, sGrassChunkBuf, 0, 0, 0, FALSE },
	};

	const bool drawOldAtlas = shadows->DeferredCaptureReady && shadows->ShadowAtlasOldSurface;

	for (int cascade = ShadowsExteriorEffect::MapNear; cascade <= ShadowsExteriorEffect::MapFar; cascade++) {
		if (!(SunCascadesDrawnMask & (1u << cascade))) continue;
		if (cascade > ShadowsExteriorEffect::MapNear) {
			if (!(GrassShadows::Reach > 0.0f)) continue;
			const D3DXVECTOR4& inner = shadows->ShadowMaps[cascade - 1].ShadowMapCascadeCenterRadius;
			const float innerSplit = ((const float*)&shadows->Constants.ShadowMapRadius)[cascade - 1];
			const float handover = (std::max)(0.1f * inner.w, (std::min)(shadows->Constants.ForwardData.w, inner.w));
			if (innerSplit - handover >= GrassShadows::Reach) continue;
		}

		const ShadowsExteriorEffect::ShadowMapSettings& map = shadows->ShadowMaps[cascade];
		const auto& initCmds = (cascade == ShadowsExteriorEffect::MapNear && sGrassShadowNearInitCmds.size() == batchCount)
			? sGrassShadowNearInitCmds : sGrassShadowInitCmds;
		if (!UploadBufferChunked(ext, sGrassIndBuf, 0, initCmds.data(), batchCount * (UINT)sizeof(DrawIndexedIndirectCmd))) continue;

		GrassCullPushData cullPc = {};
		for (int c = 0; c < 4; c++) {
			cullPc.shadowVpRows[c][0] = map.ShadowCameraToLight.m[0][c];
			cullPc.shadowVpRows[c][1] = map.ShadowCameraToLight.m[1][c];
			cullPc.shadowVpRows[c][2] = map.ShadowCameraToLight.m[2][c];
			cullPc.shadowVpRows[c][3] = map.ShadowCameraToLight.m[3][c];
		}
		if (cascade > ShadowsExteriorEffect::MapNear) {
			const float reachStart = (std::max)(GrassShadows::Reach, 64.0f);
			const float reachEnd   = reachStart + 256.0f;
			cullPc.shadowParams[0] = reachEnd * reachEnd;
			cullPc.shadowParams[1] = reachStart;
			cullPc.shadowParams[2] = 1.0f / (reachEnd - reachStart);
			cullPc.shadowParams[3] = GrassCardLod::ComputeShadowThinStrength(
				(uint32_t)lrintf((std::max)(sSmoothedGrassTufts, 0.0f)), sSmoothedGrassAvgTris);
		}
		cullPc.meta[0] = 1u;
		cullPc.meta[1] = 2u * kMaxGrassVisPerBucket;
		cullPc.meta[2] = 0u;
		cullPc.meta[3] = (UInt32)cascade;

		NVR_EXT_DISPATCH_DESC dd = {};
		dd.pPipeline    = sGrassCullPipe;
		dd.BindingCount = _countof(cullB);
		dd.pBindings    = cullB;
		dd.pPushData    = &cullPc;
		dd.PushDataSize = sizeof(cullPc);
		dd.GroupsX      = sGrassChunkCount;
		dd.GroupsY      = 1u;
		dd.GroupsZ      = 1u;
		ext->Dispatch(&dd);

		GrassShadowPushData drawPc = {};
		std::memcpy(drawPc.vpRows, cullPc.shadowVpRows, sizeof(drawPc.vpRows));
		drawPc.meta[0] = 2u * kMaxGrassVisPerBucket;
		drawPc.meta[1] = (cascade > ShadowsExteriorEffect::MapNear) ? 1u : 0u;

		NVR_EXT_BINDLESS_DRAW_DESC drawDesc = {};
		drawDesc.pPipeline          = sGrassShadowPipe;
		drawDesc.TargetCount        = 1u;
		drawDesc.Targets[0]         = { shadows->ShadowAtlasSurface, 0, 0, FALSE };
		drawDesc.pDepthStencil      = nullptr;
		drawDesc.ViewportX          = (INT)map.ShadowMapViewPort.X;
		drawDesc.ViewportY          = (INT)map.ShadowMapViewPort.Y;
		drawDesc.ViewportWidth      = map.ShadowMapViewPort.Width;
		drawDesc.ViewportHeight     = map.ShadowMapViewPort.Height;
		drawDesc.CullMode           = NVR_EXT_CULL_NONE;
		drawDesc.Multisample        = FALSE;
		drawDesc.StorageBufferCount = 5u;
		drawDesc.pStorageBuffers[0] = sGrassFrameBuf;
		drawDesc.pStorageBuffers[1] = sGrassBatchBuf;
		drawDesc.pStorageBuffers[2] = sGrassTuftBuf;
		drawDesc.pStorageBuffers[3] = sGrassVisBuf;
		drawDesc.pStorageBuffers[4] = sVertexBuf;
		drawDesc.pIndexBuffer       = sIndexBuf;
		drawDesc.pIndirectArgs      = sGrassIndBuf;
		drawDesc.IndirectOffset     = 0u;
		drawDesc.IndirectStride     = sizeof(DrawIndexedIndirectCmd);
		drawDesc.pCountBuffer       = nullptr;
		drawDesc.CountOffset        = 0u;
		drawDesc.MaxDrawCount       = batchCount;
		drawDesc.pPushData          = &drawPc;
		drawDesc.PushDataSize       = sizeof(drawPc);
		sBindless->DrawBindlessIndirectCount(&drawDesc);
		if (drawOldAtlas) {
			drawDesc.Targets[0] = { shadows->ShadowAtlasOldSurface, 0, 0, FALSE };
			sBindless->DrawBindlessIndirectCount(&drawDesc);
		}
	}

	LARGE_INTEGER t1;
	QueryPerformanceCounter(&t1);
	const float ms = sQpcInvMs > 0.0 ? (float)((double)(t1.QuadPart - t0.QuadPart) * sQpcInvMs) : 0.0f;
	sGrassMs += ms;
	sGrassMsSum += ms;
	Stats.grassMs = sGrassMs;
}

void RenderGrassCards(IDirect3DDevice9* dev) {
	auto unclaimGrass = [&](const char* why) {
		static UInt32 sBailLogs = 0u;
		if (sGrassActive && sBailLogs < 8u) {
			sBailLogs++;
			Logger::Log("[WARN] GpuDrivenWorld: RenderGrassCards bailed (%s)", why ? why : "?");
		}
		sGrassActive = false;
		sGrassAllClaimed = false;
		sClaimedGrassPasses.Clear();
	};
	if (!sGrassActive || !sGrassReady || !sGrassDrawPipe || !CapturedNormals::InSpan || !dev) {
		if (sGrassActive) unclaimGrass("not-ready-or-no-span");
		return;
	}

	if (sQpcInvMs == 0.0) {
		LARGE_INTEGER freq;
		QueryPerformanceFrequency(&freq);
		sQpcInvMs = freq.QuadPart > 0 ? (1000.0 / (double)freq.QuadPart) : 0.0;
	}
	LARGE_INTEGER t0;
	QueryPerformanceCounter(&t0);

	ComPtr<IDirect3DSurface9> rt0, ds;
	if (FAILED(dev->GetRenderTarget(0, &rt0.ptr)) || !rt0.ptr) { unclaimGrass("no-rt0"); return; }
	if (FAILED(dev->GetDepthStencilSurface(&ds.ptr)) || !ds.ptr) { unclaimGrass("no-ds"); return; }

	IDirect3DSurface9* rt1 = CapturedNormals::AlbedoDrawSurface();
	IDirect3DSurface9* rt2 = CapturedNormals::MaterialDrawSurface();
	IDirect3DSurface9* rt3 = CapturedNormals::DrawSurface();
	if (!rt1 || !rt2 || !rt3) { unclaimGrass("no-gbuf-rts"); return; }

	D3DSURFACE_DESC d0 = {}, d1 = {};
	if (FAILED(rt0.ptr->GetDesc(&d0)) || FAILED(rt1->GetDesc(&d1)) ||
		d0.Width != d1.Width || d0.Height != d1.Height || d0.MultiSampleType != d1.MultiSampleType) {
		unclaimGrass("rt-desc-mismatch");
		return;
	}

	static GpuTimer gdwGrassCardsTimer("  GDW: grass cards");
	GpuProfileScope gdwGrassCardsGpu(gdwGrassCardsTimer, dev);

	D3DVIEWPORT9 sceneVp = {};
	RenderRect::ResolveSceneViewport(dev, false, false, sceneVp);
	const UINT activeW = sceneVp.Width  ? sceneVp.Width  : d0.Width;
	const UINT activeH = sceneVp.Height ? sceneVp.Height : d0.Height;
	if (!activeW || !activeH) { unclaimGrass("zero-vp"); return; }

	ID3D9NvrExt* ext = DxvkCompute::Extension();
	const bool reversed = TheRenderManager->IsReversedDepth();

	// Phase 3: Build current-frame opaque-world reversed-Z Hi-Z pyramid from the depth buffer
	// right before grass draws (terrain + buildings + rocks present, zero grass, zero 1-frame lag).
	// Uses its own sGrassHizBuf so sMidHizBuf stays intact for RenderDeferredPayload's Pass-2 re-cull.
	Occlusion::MipLayout grassHizLvl[kHizLevels] = {};
	bool grassHizValid = false;
	ID3D9NvrExtBuffer* hizBuf = sDummyHizBuf;
	if (reversed && sHizBasePipe && sHizMipPipe && TheTextureManager && TheTextureManager->DepthTexture) {
		UINT midElems = 0u;
		ComputePyramid(activeW, activeH, grassHizLvl, midElems);
		if (EnsureGrassHizCapacity(midElems)) {
			IDirect3DTexture9* depthTex = TheTextureManager->DepthTexture;
			TheRenderManager->ResolveDepthBuffer(depthTex);

			struct HizBasePush { UInt32 size[4]; UInt32 origin[4]; };
			static_assert(sizeof(HizBasePush) == 32, "GpuWorldHizBuild.comp HizBasePush");
			const HizBasePush hizBasePush = {
				{ activeW, activeH, grassHizLvl[0].w, grassHizLvl[0].h },
				{ (UInt32)sceneVp.X, (UInt32)sceneVp.Y, 0u, 0u }
			};
			const NVR_EXT_RESOURCE_BINDING hb[] = {
				{ 0, NVR_EXT_BIND_SAMPLED_IMAGE,  depthTex,     0, 0, 0, FALSE },
				{ 0, NVR_EXT_BIND_STORAGE_BUFFER, sGrassHizBuf, 0, 0, 0, FALSE },
			};
			NVR_EXT_DISPATCH_DESC dBase = {};
			dBase.pPipeline    = sHizBasePipe;
			dBase.BindingCount = _countof(hb);
			dBase.pBindings    = hb;
			dBase.pPushData    = &hizBasePush;
			dBase.PushDataSize = sizeof(hizBasePush);
			dBase.GroupsX      = grassHizLvl[0].w;
			dBase.GroupsY      = grassHizLvl[0].h;
			dBase.GroupsZ      = 1u;
			if (SUCCEEDED(ext->Dispatch(&dBase))) {
				const NVR_EXT_RESOURCE_BINDING hm[] = {
					{ 0, NVR_EXT_BIND_STORAGE_BUFFER, sGrassHizBuf, 0, 0, 0, FALSE },
				};
				bool mipOk = true;
				for (UINT L = 1u; L < kHizLevels; L++) {
					const UInt32 mipPush[8] = {
						grassHizLvl[L - 1u].off, grassHizLvl[L - 1u].w, grassHizLvl[L - 1u].h, 0u,
						grassHizLvl[L].off,      grassHizLvl[L].w,      grassHizLvl[L].h,      0u
					};
					NVR_EXT_DISPATCH_DESC dMip = {};
					dMip.pPipeline    = sHizMipPipe;
					dMip.BindingCount = _countof(hm);
					dMip.pBindings    = hm;
					dMip.pPushData    = mipPush;
					dMip.PushDataSize = sizeof(mipPush);
					dMip.GroupsX      = (grassHizLvl[L].w + 7u) / 8u;
					dMip.GroupsY      = (grassHizLvl[L].h + 7u) / 8u;
					dMip.GroupsZ      = 1u;
					if (FAILED(ext->Dispatch(&dMip))) { mipOk = false; break; }
				}
				if (mipOk) {
					grassHizValid = true;
					hizBuf = sGrassHizBuf;
				}
			}
		}
	}

	// Phase B: Snapshot pre-grass terrain albedo + smooth normal + distance into compact 240x135 SSBO
	// so grass roots blend seamlessly into the dirt/mud beneath with depth-aware bilateral rejection.
	bool grassTerrainValid = false;
	if (sGrassTerrainPipe && sGrassTerrainBuf &&
		CapturedNormals::AlbedoTexture && CapturedNormals::Texture && CapturedNormals::MaterialTexture) {
		struct TerrainSnapPush { UInt32 size[4]; UInt32 origin[4]; };
		static_assert(sizeof(TerrainSnapPush) == 32, "GpuGrassTerrainSnap.comp Push");
		const TerrainSnapPush snapPush = {
			{ activeW, activeH, kGrassTerrainW, kGrassTerrainH },
			{ (UInt32)sceneVp.X, (UInt32)sceneVp.Y, 0u, 0u }
		};
		const NVR_EXT_RESOURCE_BINDING snapB[] = {
			{ 0, NVR_EXT_BIND_SAMPLED_IMAGE,  CapturedNormals::AlbedoTexture,   0, 0, 0, FALSE },
			{ 1, NVR_EXT_BIND_SAMPLED_IMAGE,  CapturedNormals::Texture,         0, 0, 0, FALSE },
			{ 2, NVR_EXT_BIND_SAMPLED_IMAGE,  CapturedNormals::MaterialTexture, 0, 0, 0, FALSE },
			{ 0, NVR_EXT_BIND_STORAGE_BUFFER, sGrassTerrainBuf,                 0, 0, 0, FALSE },
		};
		NVR_EXT_DISPATCH_DESC dSnap = {};
		dSnap.pPipeline    = sGrassTerrainPipe;
		dSnap.BindingCount = _countof(snapB);
		dSnap.pBindings    = snapB;
		dSnap.pPushData    = &snapPush;
		dSnap.PushDataSize = sizeof(snapPush);
		dSnap.GroupsX      = (kGrassTerrainW + 7u) / 8u;
		dSnap.GroupsY      = (kGrassTerrainH + 7u) / 8u;
		dSnap.GroupsZ      = 1u;
		if (SUCCEEDED(ext->Dispatch(&dSnap))) {
			grassTerrainValid = true;
		}
	}

	if (!UploadGrassFrameAndBatches(true, activeW, activeH, grassHizLvl, grassHizValid, (UINT)sceneVp.X, (UINT)sceneVp.Y, grassTerrainValid)) { unclaimGrass("upload-frame"); return; }

	const UINT batchCount = (UINT)sGrassBatches.size();
	if (!batchCount || sGrassInitCmds.size() != (size_t)kGrassRingCount * batchCount || !sGrassChunkCount || !sGrassChunkBuf) { unclaimGrass("bad-batches"); return; }

	if (!UploadBufferChunked(ext, sGrassIndBuf, 0, sGrassInitCmds.data(), kGrassRingCount * batchCount * (UINT)sizeof(DrawIndexedIndirectCmd))) { unclaimGrass("upload-ind"); return; }

	const bool wantStats = (sReadback && sGrassCountRb && !sGrassRbQueued && !sGrassRbLogged);
	if (wantStats) {
		const UInt32 zeros[kGrassStatsBytes / 4] = {};
		if (!UploadBufferChunked(ext, sGrassCountBuf, 0, zeros, kGrassStatsBytes)) { unclaimGrass("upload-counts"); return; }
	}

	const NVR_EXT_RESOURCE_BINDING cullB[] = {
		{ 0, NVR_EXT_BIND_STORAGE_BUFFER, sGrassFrameBuf, 0, 0, 0, FALSE },
		{ 1, NVR_EXT_BIND_STORAGE_BUFFER, sGrassBatchBuf, 0, 0, 0, FALSE },
		{ 2, NVR_EXT_BIND_STORAGE_BUFFER, sGrassTuftBuf,  0, 0, 0, FALSE },
		{ 3, NVR_EXT_BIND_STORAGE_BUFFER, hizBuf,         0, 0, 0, FALSE },
		{ 4, NVR_EXT_BIND_STORAGE_BUFFER, sGrassVisBuf,   0, 0, 0, FALSE },
		{ 5, NVR_EXT_BIND_STORAGE_BUFFER, sGrassIndBuf,   0, 0, 0, FALSE },
		{ 6, NVR_EXT_BIND_STORAGE_BUFFER, sGrassCountBuf, 0, 0, 0, FALSE },
		{ 7, NVR_EXT_BIND_STORAGE_BUFFER, sGrassChunkBuf, 0, 0, 0, FALSE },
	};
	GrassCullPushData cullPc = {};
	cullPc.meta[0] = 0u;
	cullPc.meta[1] = kGrassRingCount * 2u * kMaxGrassVisPerBucket;
	cullPc.meta[2] = wantStats ? 1u : 0u;

	NVR_EXT_DISPATCH_DESC dd = {};
	dd.pPipeline    = sGrassCullPipe;
	dd.BindingCount = _countof(cullB);
	dd.pBindings    = cullB;
	dd.pPushData    = &cullPc;
	dd.PushDataSize = sizeof(cullPc);
	dd.GroupsX      = sGrassChunkCount;
	dd.GroupsY      = 1u;
	dd.GroupsZ      = 1u;
	const HRESULT hrDisp = ext->Dispatch(&dd);
	if (FAILED(hrDisp)) {
		unclaimGrass("cull-dispatch");
		return;
	}

	NVR_EXT_DEPTH_STENCIL dsDesc = {};
	dsDesc.pResource        = ds.ptr;
	dsDesc.DepthTest        = TRUE;
	dsDesc.DepthWrite       = TRUE;
	dsDesc.DepthCompare     = reversed ? NVR_EXT_COMPARE_GREATER_EQUAL : NVR_EXT_COMPARE_LESS_EQUAL;
	dsDesc.StencilReadMask  = 0xFFu;
	dsDesc.StencilWriteMask = 0xFFu;

	NVR_EXT_BINDLESS_DRAW_DESC drawDesc = {};
	drawDesc.pPipeline          = sGrassDrawPipe;
	drawDesc.TargetCount        = 4u;
	drawDesc.Targets[0]         = { rt0.ptr, 0, 0, FALSE };
	drawDesc.Targets[1]         = { rt1,     0, 0, FALSE };
	drawDesc.Targets[2]         = { rt2,     0, 0, FALSE };
	drawDesc.Targets[3]         = { rt3,     0, 0, FALSE };
	drawDesc.pDepthStencil      = &dsDesc;
	drawDesc.ViewportX          = (INT)sceneVp.X;
	drawDesc.ViewportY          = (INT)sceneVp.Y;
	drawDesc.ViewportWidth      = activeW;
	drawDesc.ViewportHeight     = activeH;
	drawDesc.Multisample        = (d0.MultiSampleType != D3DMULTISAMPLE_NONE) ? TRUE : FALSE;
	drawDesc.StorageBufferCount = 6u;
	drawDesc.pStorageBuffers[0] = sGrassFrameBuf;
	drawDesc.pStorageBuffers[1] = sGrassBatchBuf;
	drawDesc.pStorageBuffers[2] = sGrassTuftBuf;
	drawDesc.pStorageBuffers[3] = sGrassVisBuf;
	drawDesc.pStorageBuffers[4] = sVertexBuf;
	drawDesc.pStorageBuffers[5] = sGrassTerrainBuf;
	drawDesc.pIndexBuffer       = sIndexBuf;
	drawDesc.pIndirectArgs      = sGrassIndBuf;
	drawDesc.IndirectStride     = sizeof(DrawIndexedIndirectCmd);
	drawDesc.pCountBuffer       = nullptr;
	drawDesc.CountOffset        = 0u;

	// Phase 2: Emit draws in strict front-to-back distance ring order (0=near LOD0, 1=mid LOD0, 2=LOD1, 3=LOD2)
	HRESULT hrDraw0 = S_OK, hrDraw1 = S_OK;
	bool anyDrawOk = false;
	bool anyDrawAttempted = false;
	for (UINT ring = 0u; ring < kGrassRingCount; ring++) {
		const UINT ringBase = ring * batchCount;
		if (sGrassBackBatches > 0u) {
			anyDrawAttempted = true;
			drawDesc.CullMode       = NVR_EXT_CULL_BACK;
			drawDesc.IndirectOffset = ringBase * (UINT)sizeof(DrawIndexedIndirectCmd);
			drawDesc.MaxDrawCount   = sGrassBackBatches;
			const HRESULT hr = sBindless->DrawBindlessIndirectCount(&drawDesc);
			if (ring == 0u) hrDraw0 = hr;
			if (SUCCEEDED(hr)) anyDrawOk = true;
		}
		if (sGrassTwoBatches > 0u) {
			anyDrawAttempted = true;
			drawDesc.CullMode       = NVR_EXT_CULL_NONE;
			drawDesc.IndirectOffset = (ringBase + sGrassBackBatches) * (UINT)sizeof(DrawIndexedIndirectCmd);
			drawDesc.MaxDrawCount   = sGrassTwoBatches;
			const HRESULT hr = sBindless->DrawBindlessIndirectCount(&drawDesc);
			if (ring == 0u) hrDraw1 = hr;
			if (SUCCEEDED(hr)) anyDrawOk = true;
		}
	}
	if (anyDrawAttempted && !anyDrawOk) {
		unclaimGrass("draw-failed");
	}
	if (sGrassActive) {
		CapturedNormals::Drawn         = true;
		CapturedNormals::MaterialDrawn = true;
		CapturedNormals::AlbedoDrawn   = true;
		if (DeferredLamps::Live)
			DeferredLamps::DeferredBindsThisSpan++;
		if (DeferredSun::Live && TheShaderManager && TheShaderManager->GameState.isExterior)
			DeferredSun::LightFreeBindsThisSpan++;
		if (ManyLamps::ListsFrame != ManyLamps::FrameId && !ManyLamps::TableFailed &&
			(ManyLamps::StandaloneLive || (DeferredLamps::Live && ManyLamps::WorldBuild()))) {
			ManyLamps::WorldDraw = true;
			ManyLamps::BuildTable();
		}
	}

	if (wantStats) {
		if (SUCCEEDED(sReadback->CopyToReadback(sGrassCountRb, 0, sGrassCountBuf, 0, kGrassStatsBytes)))
			sGrassRbQueued = true;
	}

	static bool sLoggedFirstGrassDraw = false;
	if (!sLoggedFirstGrassDraw) {
		sLoggedFirstGrassDraw = true;
		const GpuGrassBatch& b0 = sGrassBatches[0];
		Logger::Log("UNOFFICIAL GpuDrivenWorld: first grass draw (batches=%u[back=%u two=%u] tufts=%u chunks=%u cam=(%.1f,%.1f,%.1f) vp=%ux%u tex=(%u,%u) lod=(%.2f,%.2f,%.1f,%.2f) fade=%.1f avgTris=%.0f lodDist=(%.0f,%.0f) thin=(%.0f,%.2f) hr=(0x%08X,0x%08X,0x%08X))",
			batchCount, sGrassBackBatches, sGrassTwoBatches, sGrassTufts, sGrassChunkCount,
			(float)sCamOrigin[0], (float)sCamOrigin[1], (float)sCamOrigin[2],
			activeW, activeH, b0.texAndTufts[0], b0.texAndTufts[1],
			b0.lodBatch[0], b0.lodBatch[1], b0.lodBatch[2], b0.lodBatch[3], sGrassFadeStart,
			sSmoothedGrassAvgTris, sLastGrassThinLod.lod1Dist, sLastGrassThinLod.lod2Dist,
			sLastGrassThinLod.thinStart, sLastGrassThinLod.thinStrength,
			(unsigned)hrDisp, (unsigned)hrDraw0, (unsigned)hrDraw1);
	}

	LARGE_INTEGER t1;
	QueryPerformanceCounter(&t1);
	const float ms = sQpcInvMs > 0.0 ? (float)((double)(t1.QuadPart - t0.QuadPart) * sQpcInvMs) : 0.0f;
	sGrassMs += ms;
	sGrassMsSum += ms;
	Stats.grassMs = sGrassMs;
}

void OnFrameEnd() {
	sWorldDrawnThisFrame = false;
	RefreshSettings();
	if (!sOuterTickedThisFrame)
		OuterRingLod::PollIdle();
	sOuterTickedThisFrame = false;
	sGrassActive = false;
	sGrassAllClaimed = false;
	sClaimedGrassPasses.Clear();
	if (sReadback) {
		PollReadback();
		if (sGrassCountRb && sGrassRbQueued && !sGrassRbLogged) {
			UInt32 gcnt[kGrassStatsBytes / 4] = {};
			if (sReadback->TryReadback(sGrassCountRb, 0, kGrassStatsBytes, gcnt) == S_OK) {
				sGrassRbQueued = false;
				sGrassRbLogged = true;
				Logger::Log("UNOFFICIAL GpuDrivenWorld: first grass cull counts (visBack=%u visTwo=%u total=%u[lod0=%u lod1=%u lod2=%u] fade=%u[dist=%u lod=%u] thin=%u frustum=%u hiz=%u)",
					gcnt[0], gcnt[1], gcnt[2], gcnt[9], gcnt[10], gcnt[11], gcnt[3], gcnt[6], gcnt[7], gcnt[8], gcnt[4], gcnt[5]);
			}
		}
	}
	if (GpuTimer::Enabled && (Stats.active || Stats.grassClaimed > 0u || Stats.shadowCascades > 0u || Stats.cubeFaces > 0u)) {
		static UInt32 logFrames = 0;
		if (++logFrames >= 240u) {
			const double avgBeginMs  = sBeginMsSum / (double)logFrames;
			const double avgRenderMs = sRenderMsSum / (double)logFrames;
			const double avgShadowMs = sShadowMsSum / (double)logFrames;
			const double avgCubeMs   = sCubeMsSum / (double)logFrames;
			const double avgGrassMs  = sGrassMsSum / (double)logFrames;
			const double avgLeafMs   = sLeafMsSum / (double)logFrames;
			const double avgRing0Ms  = sRing0MsSum / (double)logFrames;
			sBeginMsSum  = 0.0;
			sRenderMsSum = 0.0;
			sShadowMsSum = 0.0;
			sCubeMsSum   = 0.0;
			sGrassMsSum  = 0.0;
			sLeafMsSum   = 0.0;
			sRing0MsSum  = 0.0;
			logFrames = 0;
			char fbBuf[256], flBuf[256];
			FormatFallbackReasons(Stats.fallbackReasons, fbBuf, sizeof(fbBuf));
			FormatFlagBits(Stats.skipFl0Bits, Stats.skipFl1Bits, flBuf, sizeof(flBuf));
			const UInt32 grassSkipsLogged = sGrassUploadSkips;
			sGrassUploadSkips = 0u;
			Logger::Log("GPU DRIVEN WORLD: claimed=%u skinned=%u(%u) (p1Back=%u p1Two=%u p2Back=%u p2Two=%u, frustum=%u hiz=%u), fog=%u env=%u nolight=%u lfade=%u blend=%u, ring0=%uc/%ur(%uw)/%ug(hit=%u skip=%u dem=%u r0hiz=%u r0sh=%u(sk=%u) %.2fms), grass=%u(t=%u fb=%u gskip=%u %.2fms), leaves=%u(fb=%u %.2fms), meshes=%u, texSlots=%u, texReg=%u hit=%u, begin=%.2fms render=%.2fms, shadow=%u(skin=%u fb=%u c=%u %.2fms), cube=%u(skin=%u fb=%u f=%u %.2fms), fallback=%u [%s matSub(rmaos=%u cloth=%u tree=%u plant=%u pb=%u dbg=%u)]%s",
				Stats.claimed, Stats.skinnedClaimed, Stats.skinnedParts,
				Stats.pass1Back, Stats.pass1TwoSided, Stats.pass2Back, Stats.pass2TwoSided,
				Stats.frustumCulled, Stats.hizOccluded,
				Stats.companionFogClaimed, Stats.companionEnvClaimed, Stats.noLightClaimed, sLandFadeSkipped, sBlendClaimed,
				Stats.ring0Cells, Stats.ring0Refs, Stats.ring0WholeRefs, Stats.ring0Geoms,
				Stats.ring0Claimed, Stats.ring0AccumSkipped, Stats.ring0Demoted, sRing0HizActive,
				Stats.ring0ShadowCascades, Stats.ring0ShadowSkipped, avgRing0Ms,
				Stats.grassClaimed, Stats.grassTufts, Stats.grassFallback, grassSkipsLogged, avgGrassMs,
				Stats.leafClaimed, Stats.leafFallback, avgLeafMs,
				Stats.cachedMeshes, Stats.textureSlots,
				Stats.texRegCalls, Stats.texCacheHits, avgBeginMs, avgRenderMs,
				Stats.shadowClaimed, Stats.shadowSkinned, Stats.shadowFallback, Stats.shadowCascades, avgShadowMs,
				Stats.cubeClaimed, Stats.cubeSkinned, Stats.cubeFallback, Stats.cubeFaces, avgCubeMs,
				Stats.fallbackPasses, fbBuf,
				sSkipMatSub[1], sSkipMatSub[2], sSkipMatSub[3], sSkipMatSub[4], sSkipMatSub[5], sSkipMatSub[6], flBuf);
			if (Stats.unclaimedCount > 0u) {
				char ucBuf[1024] = {};
				size_t upos = 0;
				for (unsigned i = 0u; i < Stats.unclaimedCount && upos + 1 < sizeof(ucBuf); i++) {
					const auto& u = Stats.unclaimed[i];
					const char* pn = Pointers::Functions::GetPassDescription(u.passId);
					const int n = snprintf(ucBuf + upos, sizeof(ucBuf) - upos, "%s0x%X(%s):%u[p=%08X s=%08X %s]",
						i ? " | " : "", (unsigned)u.passId, pn ? pn : "?", u.count, u.propVt, u.shaderVt, u.sampleName);
					if (n <= 0) break;
					upos += (size_t)n;
					if (upos >= sizeof(ucBuf)) break;
				}
				Logger::Log("GPU DRIVEN WORLD unclaimed: %s", ucBuf);
			}
		}
	}
}

void ReleaseResources() {
	SkinBodyMatch::Clear();
	StripCoalesce::ReleaseResources();
	Active = false;
	sPendingPayload = {};
	sGrassActive = false;
	sGrassAllClaimed = false;
	sGrassUploadedThisFrame = false;
	sInstances.clear(); sInstances.shrink_to_fit();
	sBones.clear(); sBones.shrink_to_fit();
	sPrevBones.clear(); sPrevBones.shrink_to_fit();
	sMotionHist.Release();
	sMotionEntries.clear(); sMotionEntries.shrink_to_fit();
	sMotionCmdsBack.clear(); sMotionCmdsBack.shrink_to_fit();
	sMotionCmdsTwo.clear(); sMotionCmdsTwo.shrink_to_fit();
	sMotionCmdsPack.clear(); sMotionCmdsPack.shrink_to_fit();
	sMotionPrevValid = false;
	sMotionPrevFrame = 0xFFFFFFFFu;
	sWorldDrawnThisFrame = false;
	sMotionReady = false;
	sTmpSkinBones.clear(); sTmpSkinBones.shrink_to_fit();
	sTmpVerts.clear(); sTmpVerts.shrink_to_fit();
	sTmpIndices.clear(); sTmpIndices.shrink_to_fit();
	sShadowInstScratch.clear(); sShadowInstScratch.shrink_to_fit();
	sShadowBoneScratch.clear(); sShadowBoneScratch.shrink_to_fit();
	for (auto& b : sShadowIndBuckets) { b.clear(); b.shrink_to_fit(); }
	sShadowIndPackScratch.clear(); sShadowIndPackScratch.shrink_to_fit();
	for (auto& v : sShadowOrigScratch) { v.clear(); v.shrink_to_fit(); }
	sShadowKeepScratch.clear(); sShadowKeepScratch.shrink_to_fit();
	sFrameShadowSkinCache.Release();
	sFrameShadowRigidCache.Release();
	sFrameBuiltSkinCache.Release();
	sFrameBuiltSkinBones.clear(); sFrameBuiltSkinBones.shrink_to_fit();
	sFrameBuiltSkinFrame = ~0u;
	sFramePlantClassCache.Release();
	sPendingShadowSkins.clear();
	sClaimedPasses.Clear();
	sClaimedAdGeom.Clear();
	sClaimedL30Geom.Clear();
	sClaimedSkinGeom.Clear();
	sClaimedParallaxGeom.Clear();
	sClaimedBlendPasses.Clear();
	sBlendActive = false;
	sBlendFrameValid = false;
	sBlendClaimed = 0u;
	sClaimedGrassPasses.Clear();
	sGrassPatchCache.clear();
	sLastUploadedGrassBatches.clear();
	sLastUploadedGrassBatches.shrink_to_fit();
	sGrassBufEpoch = 0u;
	sGrassUploadSkips = 0u;
	sBindlessTexEpoch++;
	sGrassNormalTexSlots.clear();
	for (auto& kv : sAlphaMipByKey) {
		if (kv.second.tex) {
			kv.second.tex->Release();
			kv.second.tex = nullptr;
		}
	}
	sAlphaMipByKey.clear();
	sAlphaMipFastCache.clear();
	sAlphaMipRebuiltCount = 0u;
	sAlphaMipLoggedCount = 0u;
	sSourceTexSlots.clear();
	sGrassBatches.clear(); sGrassBatches.shrink_to_fit();
	sGrassBatchLods.clear(); sGrassBatchLods.shrink_to_fit();
	sGrassBatchDistSq.clear(); sGrassBatchDistSq.shrink_to_fit();
	sGrassInitCmds.clear(); sGrassInitCmds.shrink_to_fit();
	sGrassShadowInitCmds.clear(); sGrassShadowInitCmds.shrink_to_fit();
	sGrassShadowNearInitCmds.clear(); sGrassShadowNearInitCmds.shrink_to_fit();
	sLastGrassEmaMs = 0ull;
	sGrassBackBatches = 0;
	sGrassTwoBatches = 0;
	sSmoothedGrassTufts = 0.0f;
	sSmoothedGrassAvgTris = 0.0f;
	sLastGrassThinLod = {};
	sFrameTexCache.Clear();
	sFrameRawTexCache.Release();
	sSteadyTexSlots.clear();
	sGeoClaimCache.clear();
	sGeoClaimCacheDynKey = 0ull;
	sMeshCache.clear();
	InvalidateMeshFrontCache();
	sMeshPoolEpoch++;
	sGrassMeshEpoch++;
	sVertAlloc.Reset(kMaxVertices);
	sIdxAlloc.Reset(kMaxIndices);
	sRetiredMeshSpans.clear();
	sRetiredBindlessSlots.clear();
	for (auto& rt : sRetiredAlphaMipTexes) {
		if (rt.tex) rt.tex->Release();
	}
	sRetiredAlphaMipTexes.clear();
	sRetiredVerts = 0u;
	sRetiredIndices = 0u;
	sInnerFrameSeq = 0;
	sFramesSinceReset = 0u;
	sGeomPoolHitFull = false;
	sBindlessHitFull = false;
	sListReady = false;
	sOuterTickedThisFrame = false;
	sGrassTuftCursor = 0;
	sGrassMaxBatchTufts = 0;
	sGrassFadeStart = 0.0f;
	sGrassFadeRange = 0.0f;
	sGrassAddlX = 1.0f;
	sTextureSlots = 0;
	sShadowInstCursor = 0;
	sShadowBoneCursor = 0;
	sShadowIndCursor  = 0;
	sLastCell       = nullptr;
	sLastWorldSpace = nullptr;
	sLastInterior   = false;
	sLastCellStats  = {};

	for (int i = 0; i < 4; i++) {
		DxvkCompute::Drop(sStatsRb[i]);
		sRbPending[i] = false;
	}
	DxvkCompute::Drop(sGrassCountRb);
	sGrassRbQueued = false;
	sGrassRbLogged = false;
	DxvkCompute::Drop(sVertexBuf);
	DxvkCompute::Drop(sIndexBuf);
	DxvkCompute::Drop(sInstanceBuf);
	DxvkCompute::Drop(sOuterInstBuf);
	DxvkCompute::Drop(sMaterialBuf);
	DxvkCompute::Drop(sBoneBufs[0]);
	DxvkCompute::Drop(sBoneBufs[1]);
	sBoneBuf = nullptr;
	sPrevBoneBuf = nullptr;
	sBoneRing = 0u;
	DxvkCompute::Drop(sMotionPipe);
	DxvkCompute::Drop(sMotionInstBuf);
	DxvkCompute::Drop(sMotionIndBuf);
	DxvkCompute::Drop(sFrameBuf);
	DxvkCompute::Drop(sIndirectBuf);
	DxvkCompute::Drop(sCountBuf);
	DxvkCompute::Drop(sOuterFrameBuf);
	DxvkCompute::Drop(sOuterIndirectBuf);
	DxvkCompute::Drop(sOuterCountBuf);
	DxvkCompute::Drop(sRing0ShadowAlphaPipe);
	DxvkCompute::Drop(sRing0ShadowOpaquePipe);
	DxvkCompute::Drop(sRing0ShadowCullPipe);
	DxvkCompute::Drop(sRing0ShadowCountBuf);
	DxvkCompute::Drop(sRing0ShadowIndBuf);
	DxvkCompute::Drop(sRing0ShadowFrameBuf);
	DxvkCompute::Drop(sRing0RejectedBuf);
	DxvkCompute::Drop(sRing0CountBuf);
	DxvkCompute::Drop(sRing0IndirectBuf);
	DxvkCompute::Drop(sRing0FrameBuf);
	DxvkCompute::Drop(sRing0InstBuf);
	Ring0World::InvalidateAll();
	sRing0Ready = false;
	sRing0ShadowReady = false;
	sRing0Active = false;
	sRing0TickedThisFrame = false;
	sRing0AccumSkipped = 0u;
	DxvkCompute::Drop(sRejectedBuf);
	DxvkCompute::Drop(sMidHizBuf);
	sMidHizElems = 0;
	DxvkCompute::Drop(sGrassHizBuf);
	sGrassHizElems = 0;
	DxvkCompute::Drop(sDummyHizBuf);
	DxvkCompute::Drop(sShadowInstBuf);
	DxvkCompute::Drop(sShadowIndBuf);
	DxvkCompute::Drop(sShadowBoneBuf);
	DxvkCompute::Drop(sReflCubeParamsBuf);
	DxvkCompute::Drop(sGrassFrameBuf);
	DxvkCompute::Drop(sGrassBatchBuf);
	DxvkCompute::Drop(sGrassTuftBuf);
	DxvkCompute::Drop(sGrassVisBuf);
	DxvkCompute::Drop(sGrassIndBuf);
	DxvkCompute::Drop(sGrassCountBuf);
	DxvkCompute::Drop(sGrassTerrainBuf);
	DxvkCompute::Drop(sGrassChunkBuf);
	sGrassChunks.clear();
	sLastUploadedGrassChunks.clear();
	sGrassChunkCount = 0u;
	sFrozenFaceGenLastFrame.clear();
	DxvkCompute::Drop(sLeafDrawPipe);
	DxvkCompute::Drop(sBlendMulPipe);
	DxvkCompute::Drop(sBlendAddPipe);
	DxvkCompute::Drop(sBlendAlphaPipe);
	DxvkCompute::Drop(sBlendIndirectBuf);
	DxvkCompute::Drop(sBlendInstBuf);
	sBlendPipeReady = false;
	sBlendActive = false;
	sBlendFrameValid = false;
	sClaimedBlendPasses.Clear();
	sClaimedParallaxGeom.Clear();
	DxvkCompute::Drop(sLeafCountBuf);
	DxvkCompute::Drop(sLeafIndBuf);
	DxvkCompute::Drop(sLeafDataBuf);
	DxvkCompute::Drop(sLeafIdxBuf);
	DxvkCompute::Drop(sLeafVertBuf);
	DxvkCompute::Drop(sLeafInstBuf);
	DxvkCompute::Drop(sLeafFrameBuf);
	sLeafMeshCache.clear();
	sLeafTableCache.clear();
	sLeafVertCursor = 0u;
	sLeafIdxCursor = 0u;
	sLeafDataCursor = 0u;
	sLeafReady = false;
	sLeafInitAttempted = false;
	sLeafActive = false;
	DxvkCompute::Drop(sDrawOpaquePipe);
	DxvkCompute::Drop(sDrawPipe);
	DxvkCompute::Drop(sOuterDrawOpaquePipe);
	DxvkCompute::Drop(sOuterDrawPipe);
	DxvkCompute::Drop(sCoatPipe);
	DxvkCompute::Drop(sPayloadPipe);
	DxvkCompute::Drop(sOuterPayloadPipe);
	DxvkCompute::Drop(sCoatPayloadPipe);
	DxvkCompute::Drop(sShadowOpaquePipe);
	DxvkCompute::Drop(sShadowAlphaPipe);
	DxvkCompute::Drop(sOuterShadowOpaquePipe);
	DxvkCompute::Drop(sOuterShadowAlphaPipe);
	DxvkCompute::Drop(sCubeShadowOpaquePipe);
	DxvkCompute::Drop(sCubeShadowAlphaPipe);
	DxvkCompute::Drop(sCubeShadowMinOpaquePipe);
	DxvkCompute::Drop(sCubeShadowMinAlphaPipe);
	DxvkCompute::Drop(sReflCubeOpaquePipe);
	DxvkCompute::Drop(sReflCubeAlphaPipe);
	DxvkCompute::Drop(sOuterReflCubeOpaquePipe);
	DxvkCompute::Drop(sOuterReflCubeAlphaPipe);
	DxvkCompute::Drop(sGrassDrawPipe);
	DxvkCompute::Drop(sGrassShadowPipe);
	DxvkCompute::Drop(sHizBasePipe);
	DxvkCompute::Drop(sHizMipPipe);
	DxvkCompute::Drop(sCull1Pipe);
	DxvkCompute::Drop(sCull2Pipe);
	DxvkCompute::Drop(sGrassCullPipe);
	DxvkCompute::Drop(sGrassTerrainPipe);
	DxvkCompute::Drop(sReadback);
	OuterRingLod::Shutdown();
	if (sBindless) sBindless->ResetTextures();
	DxvkCompute::Drop(sBindless2);
	sBindlessCubeReady = false;
	sCubeTexSlots.clear();
	sCubeSlotCount = 0u;
	DxvkCompute::Drop(sBindless);
	DxvkCompute::Drop(sAssetExt);
	DxvkCompute::Drop(sAsset2);

	sReady            = false;
	sGrassReady       = false;
	sGrassInitAttempted = false;
	sReflCubeReady    = false;
	sInitAttempted    = false;
	sInitedResources  = false;
	sOuterMatDescs.clear();
	sOuterMatMap.clear();
	sInnerMatDescs.clear();
	sInnerMatTable.clear();
	sInnerMatGen = 1u;
	sGrassTuftCpu.clear();
	sGrassTuftCpu.shrink_to_fit();
	sHasCoatedInsts      = false;
	sOuterMatDirty       = false;
	Stats.available   = false;
	Stats.active      = false;
}

void InvalidateMaterialCache() {
	sFrameTexCache.Clear();
	sFrameRawTexCache.Clear();
	sGeoClaimCache.clear();
	sBindlessTexEpoch++;
	Ring0World::InvalidateAll();
	sRing0Active = false;
	sRing0TickedThisFrame = false;
	sRing0AccumSkipped = 0u;
}

void ForgetRawTexture(IDirect3DTexture9* tex) {
	if (!tex) return;
	sFrameTexCache.Clear();
	sFrameRawTexCache.Clear();
	sSteadyTexSlots.erase(tex);
	sGeoClaimCache.clear();
	sBindlessTexEpoch++;
	for (auto& kv : sGrassPatchCache) {
		if (kv.second.normalTex == tex)
			kv.second.normalTex = nullptr;
	}
	bool changed = false;
	auto it = sGrassNormalTexSlots.find(tex);
	if (it != sGrassNormalTexSlots.end()) {
		const UINT slot = it->second;
		sGrassNormalTexSlots.erase(it);
		changed = true;
		QueueRetireBindlessSlot(slot);
		Ring0World::InvalidateCellsUsingSlot(slot);
	}
	auto sit = sSourceTexSlots.find(tex);
	if (sit != sSourceTexSlots.end()) {
		const UINT slot = sit->second;
		sSourceTexSlots.erase(sit);
		changed = true;
		QueueRetireBindlessSlot(slot);
		Ring0World::InvalidateCellsUsingSlot(slot);
	}
	if (changed) UpdateLiveTexSlots();
}

void ForgetSourceTexture(IDirect3DBaseTexture9* dTex) {
	if (!dTex) return;
	SkinBodyMatch::ForgetTexture(dTex);
	sFrameTexCache.Clear();
	sFrameRawTexCache.Clear();
	sSteadyTexSlots.erase(dTex);
	sGeoClaimCache.clear();
	sBindlessTexEpoch++;
	for (auto& kv : sGrassPatchCache) {
		if (kv.second.normalTex == dTex)
			kv.second.normalTex = nullptr;
	}
	// Note: dTex may point to an already-destroyed texture queued by DrainPendingForgets; use as an opaque map key only.
	bool changed = false;
	auto it = sSourceTexSlots.find(dTex);
	if (it != sSourceTexSlots.end()) {
		const UINT slot = it->second;
		sSourceTexSlots.erase(it);
		changed = true;
		QueueRetireBindlessSlot(slot);
		Ring0World::InvalidateCellsUsingSlot(slot);
	}
	auto git = sGrassNormalTexSlots.find(dTex);
	if (git != sGrassNormalTexSlots.end()) {
		const UINT slot = git->second;
		sGrassNormalTexSlots.erase(git);
		changed = true;
		QueueRetireBindlessSlot(slot);
		Ring0World::InvalidateCellsUsingSlot(slot);
	}
	auto cit = sCubeTexSlots.find(dTex);
	if (cit != sCubeTexSlots.end()) {
		const UINT slot = cit->second;
		sCubeTexSlots.erase(cit);
		sCubeSlotCount = (UInt32)sCubeTexSlots.size();
		if (sBindless2) sBindless2->UnregisterCubeSlot(slot);
		Ring0World::InvalidateAll();
	}
	if (changed) UpdateLiveTexSlots();
}

void ResetBindlessForTrim() {
	if (!sBindless) return;
	sBindless->ResetTextures();
	sCubeTexSlots.clear();
	sCubeSlotCount = 0u;
	sSourceTexSlots.clear();
	sGrassNormalTexSlots.clear();
	sSteadyTexSlots.clear();
	sFrameTexCache.Clear();
	sFrameRawTexCache.Clear();
	sGeoClaimCache.clear();
	sRetiredBindlessSlots.clear();
	sBindlessTexEpoch++;
	sLastUploadedGrassBatches.clear();
	sGrassBufEpoch = 0u;
	InitMatDefault(sOuterMatDescs, sOuterMatMap);
	sOuterMatDirty = true;
	sBindlessHitFull = false;
	UpdateLiveTexSlots();
	Ring0World::InvalidateAll();
	sRing0Active = false;
	sRing0TickedThisFrame = false;
	sRing0AccumSkipped = 0u;
	const bool isInteriorNow = (Player && Player->parentCell)
		? Player->parentCell->IsInterior()
		: (TheShaderManager && !TheShaderManager->GameState.isExterior);
	OuterRingLod::OnBindlessReset(isInteriorNow);
}

const LiveStats& GetStats() {
	return Stats;
}

} // namespace GpuDrivenWorld
