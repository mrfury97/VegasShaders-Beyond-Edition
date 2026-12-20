#pragma once

// UNOFFICIAL 2026-11-29 / 2026-12-02 Occlusion ([Main.Main.Performance] Occlusion; docs/DESIGN.md "Occlusion culling").
// Hides occluded objects, trees, land quadrants, grass groups, terrain LOD, interior lamps/cubes, sun shadow casters
// (swept volume), and GPU grass tufts whose screen-space bounds lie strictly behind opaque static world depth.
// Deferred renderer only (reads DeferredDepth::LinearTexture + CapturedNormals::Texture G-buffer).
//
// Pipeline:
//   1. GPU Hi-Z grid (AtDepth):
//      - DXVK compute path: OcclusionGrid.comp (shared-memory 10x10 with exact per-pixel actor mask) +
//        OcclusionHizMip.comp (mips 1..5) + ID3D9NvrExtReadback zero-stall CopyToReadback/TryReadback.
//      - Native D3D9 / fallback path: Shaders/OcclusionGrid.hlsl (per-pixel actor mask) + GetRenderTargetData ring.
//   2. Worker thread (BeginMain -> WaitGridReady / WaitBatchDone):
//      - Reprojects/merges newest finished readback (both Src & Prev during slow camera motion so animated signs /
//        opening doors never occlude behind them), builds CPU Hi-Z mips, and tests active static boxes off-thread.
//   3. Main-thread hooks & subsystems:
//      - BSFadeNode / BSTreeNode / BSMultiBoundNode::OnVisible hooks read pre-tested worker flags (or SSE2 +
//        coarse-first Covered() fallback), ShadowManager::SunOcclusionMask / indoor lamp & cube culling, GpuGrass Hi-Z.

#include <vector>
#include <unordered_map>
#include <cmath>
#include <cstring>
#include <float.h>
#include <emmintrin.h>
#include "GpuProfiler.h"
#include "DeferredDepth.h"
#include "CapturedNormals.h"
#include "ShaderRecord.h"
#include "RenderRect.h"
#include "DxvkCompute.h"

namespace GpuDrivenWorld { bool IsOuterActive(); bool IsOuterRefCovered(UInt32 refFid); void NotifyNearRefDrawn(UInt32 refFid); bool BeginRing0Accumulate(NiCamera* camera); bool ShouldBypassAccumulateFadeNode(void* fadeNode); }

namespace Occlusion {

	inline const char* kSection = "Main.Main.Performance";
	constexpr float kNothing = 1.0e30f;			// cell with nothing in front (sky, actors, boundary hole)
	constexpr float kNearDistance = 300.0f;		// boxes closer than this are never hidden
	constexpr float kMinRadius = 40.0f;			// smaller objects are never tested
	constexpr float kTightBoxMargin = 4.0f;		// tight vertex box padding
	constexpr float kFlatPropExtraZ = 8.0f;		// extra vertical margin for flat ground props (< 16u high)
	constexpr UInt32 kMaxAge = 6;				// max frame age of readback grid
	constexpr float kMaxMove = 400.0f;			// max camera displacement from readback grid
	constexpr int kLevels = 6;
	constexpr UINT kMaxCpuW = 320;

	inline int Mode = 0;						// this frame: 0 off, 1 hide, 2 measure only
	inline int DebugOverlay = 0;				// [Main.Main.Performance] OcclusionDebug (0/1)
	inline bool UseWorker = true;				// [Main.Main.Performance] OcclusionWorker
	inline bool Faulted = false, Installed = false, ExternalConflict = false;
	inline DWORD MainThread = 0;

	template <typename T> inline T& At(void* base, UInt32 offset) { return *(T*)((char*)base + offset); }

	// ---- engine facts (FNV 1.4.0.525) ----
	namespace Game {
		constexpr UInt32 PlayerPtr = 0x011DEA3C;
		constexpr UInt32 Form_Type = 0x04, Form_ID = 0x0C, Ref_Base = 0x20;
		constexpr UInt32 Ni_Name = 0x08, Obj_Controllers = 0x0C, Ni_Parent = 0x18, Ni_WorldBound = 0x20, Ni_Flags = 0x30;
		constexpr UInt32 Ni_WorldRotate = 0x68, Ni_WorldTranslate = 0x8C, Ni_WorldScale = 0x98;
		constexpr UInt32 Node_ChildBase = 0xA0, Node_ChildSize = 0xA6;
		constexpr UInt32 Fade_Alpha = 0xB8, Fade_MultType = 0xC4, Fade_LinkedRef = 0xCC;
		constexpr UInt32 RTTI_NiNode = 0x011F4428, RTTI_NiGeometry = 0x011F4ACC, RTTI_NiTriBasedGeom = 0x011F5B70;
		constexpr UInt32 Geo_ModelData = 0xB8, Geo_SkinInstance = 0xBC;
		constexpr UInt32 Data_Vertices = 0x08, Data_Bound = 0x10, Data_Vertex = 0x20;
		constexpr UInt32 MBNode_MultiBound = 0xAC, MB_Shape = 0x0C, MBAABB_Center = 0x0C, MBAABB_HalfExtents = 0x18, Vtbl_MBAABB = 0x0101E8E4;
		constexpr UInt32 Culler_Planes = 0x2C;
		constexpr int VSlot_GetRTTI = 2, VSlot_MBShapeWithinFrustum = 0x9C / 4;
		enum : UInt8 { kACTI = 21, kTACT = 22, kTERM = 23, kDOOR = 28, kLIGH = 30, kPWAT = 35, kCharacter = 59, kCreature = 60,
			kMissile = 61, kFlame = 64, kContBeam = 105 };
		enum : UInt32 { kLodActors = 3, kLodBodyPart = 7, kLodMenu = 8, kLodInvisible = 9 };
		constexpr UInt32 Call_MainAccumulate = 0x0087415B, Fn_AccumulateScene = 0x00B6BEE0;
		constexpr UInt32 Vtbl_FadeOnVisible = 0x010A9064, Fn_FadeOnVisible = 0x00B4E490;
		constexpr UInt32 Vtbl_TreeOnVisible = 0x010669B8, Fn_TreeOnVisible = 0x0066BF50;
		constexpr UInt32 Vtbl_MultiBoundOnVisible = 0x010C1DE8, Fn_MultiBoundOnVisible = 0x00C46F60;
	}

	typedef const void* (__thiscall* GetRTTI_t)(const void*);
	inline bool IsKindOf(void* object, UInt32 rtti) {
		const void* r = (*(GetRTTI_t**)object)[Game::VSlot_GetRTTI](object);
		for (int i = 0; r && i < 16; ++i) {
			if ((UInt32)r == rtti) return true;
			r = *(const void* const*)((const char*)r + 4);
		}
		return false;
	}
	inline const char* RttiName(void* object) {
		const void* r = (*(GetRTTI_t**)object)[Game::VSlot_GetRTTI](object);
		return r ? *(const char* const*)r : "?";
	}
	inline bool NameIs(void* node, const char* name) { const char* n = node ? At<const char*>(node, Game::Ni_Name) : nullptr; return n && strcmp(n, name) == 0; }

	struct View {
		float pos[3], fwd[3], up[3], side[3];
		float l, r, t, b, n;
		bool valid;
	};
	inline View Now = {};
	inline UInt32 NowFrame = 0;

	inline void ReadCamera(NiCamera* cam, View& v) {
		const NiMatrix33& a = cam->m_worldTransform.rot;
		const NiPoint3& p = cam->m_worldTransform.pos;
		v.pos[0] = p.x; v.pos[1] = p.y; v.pos[2] = p.z;
		for (int i = 0; i < 3; i++) { v.fwd[i] = a.data[i][0]; v.up[i] = a.data[i][1]; v.side[i] = a.data[i][2]; }
		const float hw = (cam->Frustum.Right - cam->Frustum.Left) * 0.5f, hh = (cam->Frustum.Top - cam->Frustum.Bottom) * 0.5f;
		v.l = -hw; v.r = hw; v.t = hh; v.b = -hh; v.n = cam->Frustum.Near;
		v.valid = v.r > v.l && v.t > v.b && v.n > 0.0f && !cam->Frustum.Ortho;
	}

	// ---- GPU Hi-Z + Readback ring ----
	struct MipLayout { UINT off, w, h; };
	inline void ComputeMipLayout(UINT w0, UINT h0, MipLayout out[kLevels], UINT* totalElems = nullptr) {
		UINT off = 0, w = w0, h = h0;
		for (int k = 0; k < kLevels; k++) {
			out[k] = { off, w, h };
			off += w * h;
			w = (w + 1) / 2; h = (h + 1) / 2;
		}
		if (totalElems) *totalElems = off;
	}

	inline UINT ScreenW = 0, ScreenH = 0;
	inline IDirect3DDevice9* Dev = nullptr;
	inline bool ResourcesReady = false, ResourcesAttempted = false;

	// D3D9 fallback resources
	inline ShaderRecordPixel* GridPass = nullptr;
	inline bool GridFailed = false;
	inline IDirect3DTexture9* GridTexture[4] = {};
	inline IDirect3DSurface9* GridSurface[4] = {};
	inline IDirect3DSurface9* GridSys[4] = {};
	inline bool DelayedCopy = true;

	// Vulkan compute Hi-Z + async readback resources
	inline ID3D9NvrExtReadback* ReadbackExt = nullptr;
	inline ID3D9NvrExtPipeline* GridComputePipe = nullptr;
	inline ID3D9NvrExtPipeline* MipComputePipe = nullptr;
	inline ID3D9NvrExtBuffer* GpuHizBuf[2] = {};
	inline ID3D9NvrExtBuffer* GpuAllBuf = nullptr;
	inline ID3D9NvrExtBuffer* DummyHizBuf = nullptr;
	inline ID3D9NvrExtBuffer* RbBuf[4] = {};
	inline ID3D9NvrExtBuffer* RbAllBuf[4] = {};
	inline bool ComputeFailed = false;
	inline int GpuHizCur = 0;
	inline struct GpuHizSnapshot {
		bool valid = false;
		int bufIdx = 0;
		UInt32 frame = 0;
		View view = {};
		void* place = nullptr;
		UINT rectW = 0, rectH = 0;
		MipLayout lvl[kLevels] = {};
	} GpuHizSnap[2] = {};
	inline int GpuHizLatest = -1;
	inline UInt32 LastFullHizFrame = 0;
	inline UINT LastHizRectW = 0, LastHizRectH = 0;

	inline bool ViewsMatch(const View& a, const View& b) {
		if (!a.valid || !b.valid) return false;
		const float eps = 1.0e-4f;
		for (int i = 0; i < 3; i++) {
			if (fabsf(a.pos[i] - b.pos[i]) > 1.0e-3f ||
				fabsf(a.fwd[i] - b.fwd[i]) > eps ||
				fabsf(a.up[i]  - b.up[i])  > eps ||
				fabsf(a.side[i] - b.side[i]) > eps) return false;
		}
		return fabsf(a.l - b.l) <= eps && fabsf(a.r - b.r) <= eps &&
			fabsf(a.t - b.t) <= eps && fabsf(a.b - b.b) <= eps && fabsf(a.n - b.n) <= eps;
	}

	inline UInt32 GridFrame = 0;
	inline UINT GridW = 0, GridH = 0;
	struct Copy {
		bool drawn, waiting, isCompute, hasAll;
		UInt32 frame, copyFrame;
		UINT w, h, cpuW, cpuH, cpuBytes;
		View view; void* place;
		IDirect3DQuery9* done;
	};
	inline Copy Ring[4] = {};
	inline std::vector<float> TmpRb, TmpRbAll;
	inline std::vector<float> Src, Prev, SrcAll, Half, PrevHalf, PrevReproj;
	inline std::vector<UInt8> PrevReprojSet;
	inline UINT SrcW = 0, SrcH = 0;
	inline View SrcView = {};
	inline UInt32 SrcFrame = 0;
	inline bool SrcValid = false;
	inline void* SrcPlace = nullptr;

	inline UINT PrevW = 0, PrevH = 0;
	inline View PrevView = {};
	inline UInt32 PrevFrame = 0;
	inline bool PrevValid = false;
	inline void* PrevPlace = nullptr;

	inline int CamLogs = 0, FalseLogs = 0;
	inline float SrcMinNear = 1.0f;
	inline std::vector<float> Level[kLevels];
	inline UINT LevelW[kLevels] = {}, LevelH[kLevels] = {};
	inline UINT CpuWMax = kMaxCpuW, CpuHMax = kMaxCpuW;
	inline std::vector<UInt8> LevelSet;
	inline bool Valid = false, Checking = false;
	inline int SlowLockLogs = 0;
	inline View TestView = {};
	inline bool InGridView = false, SameAim = false;
	inline float Su = 0, Ou = 0, Sw = 0, Ow = 0;

	// ---- statistics ----
	struct Stats {
		double frames = 0, validFrames = 0, stillFrames = 0, lockMax = 0, lockSlow = 0, age = 0, lockMs = 0, reprojectMs = 0, testMs = 0, copyMs = 0, gridFrames = 0, late = 0, tests = 0;
		double workerWaitMs = 0, workerJobs = 0, workerHits = 0;
		double objects = 0, objTested = 0, objHidden = 0, objGeoms = 0, objHiddenGeoms = 0;
		double moving = 0, movingHidden = 0, trees = 0, treesHidden = 0;
		double land = 0, landHidden = 0, grass = 0, grassHidden = 0, lod = 0, lodHidden = 0;
		double nearCam = 0, smallObj = 0, fading = 0, offView = 0, boxesBuilt = 0;
		double sunCasters = 0, sunHidden = 0, sunTight = 0, sunMs = 0, sunSelfSeen = 0, sunNear = 0;
		double lampsTested = 0, lampsHidden = 0, lampCubesSkipped = 0;
		double stableFrames = 0, skippedTests = 0, camMismatch = 0, placeChanged = 0, checked = 0, falseCulls = 0, checkFrames = 0, rebuiltBound = 0, animated = 0;
	};
	inline Stats S = {};
	inline LARGE_INTEGER QpcFreq = {};
	inline double MsSince(const LARGE_INTEGER& t0) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return (double)(t.QuadPart - t0.QuadPart) * 1000.0 / (double)QpcFreq.QuadPart; }

	// ---- debug overlay rects ----
	struct DebugBox { float x0, y0, x1, y1; UInt8 kind; };	// 0 hidden object, 1 false cull, 2 hidden lamp
	inline std::vector<DebugBox> DebugBoxes[2];
	inline int DebugReadIdx = 0;
	inline void PushDebugBox(float umin, float umax, float wmin, float wmax, UInt8 type) {
		if (!DebugOverlay) return;
		std::vector<DebugBox>& dst = DebugBoxes[DebugReadIdx ^ 1];
		if (dst.size() >= 512 || LevelW[0] == 0 || LevelH[0] == 0) return;
		const float sx = 1.0f / (float)LevelW[0], sy = 1.0f / (float)LevelH[0];
		dst.push_back({ (std::max)(0.0f, umin * sx), (std::max)(0.0f, wmin * sy), (std::min)(1.0f, umax * sx), (std::min)(1.0f, wmax * sy), type });
	}

	inline void WorkerStop();
	inline bool IsWorkerBusy();

	inline void OnFault(const char* where) {
		Faulted = true;
		WorkerStop();
		Logger::Log("[ERROR] UNOFFICIAL Occlusion: an exception in %s; occlusion culling is off for this session", where);
	}

	inline void ReleaseResources() {
		WorkerStop();
		for (int i = 0; i < 4; i++) {
			if (Ring[i].done) { Ring[i].done->Release(); Ring[i].done = nullptr; }
			Ring[i].drawn = Ring[i].waiting = false;
			if (GridSurface[i]) { GridSurface[i]->Release(); GridSurface[i] = nullptr; }
			if (GridTexture[i]) { GridTexture[i]->Release(); GridTexture[i] = nullptr; }
			if (GridSys[i]) { GridSys[i]->Release(); GridSys[i] = nullptr; }
			DxvkCompute::Drop(RbBuf[i]);
			DxvkCompute::Drop(RbAllBuf[i]);
		}
		for (int i = 0; i < 2; i++) { DxvkCompute::Drop(GpuHizBuf[i]); GpuHizSnap[i].valid = false; }
		GpuHizLatest = -1;
		DxvkCompute::Drop(GpuAllBuf);
		DxvkCompute::Drop(DummyHizBuf);
		DxvkCompute::Drop(GridComputePipe);
		DxvkCompute::Drop(MipComputePipe);
		if (ReadbackExt) { ReadbackExt->Release(); ReadbackExt = nullptr; }
		ResourcesReady = false;
		ResourcesAttempted = false;
	}

	// TextureManager::Initialize: only record screen geometry and clean stale buffers on size change; GPU alloc stays lazy until Mode != 0.
	inline void MakeTextures(IDirect3DDevice9* d, UINT screenW, UINT screenH) {
		QueryPerformanceFrequency(&QpcFreq);
		if (ResourcesReady && (ScreenW != screenW || ScreenH != screenH || Dev != d)) ReleaseResources();
		Dev = d; ScreenW = screenW; ScreenH = screenH;
		HMODULE m = GetModuleHandleA("d3d9.dll");
		char path[MAX_PATH] = {};
		DelayedCopy = !(m && GetModuleFileNameA(m, path, MAX_PATH) && DxvkLoader::IsDxvk(path, m));
		ResourcesAttempted = false;
	}

	inline bool UseComputePath() {
		return !ComputeFailed && DxvkCompute::Available() && ReadbackExt && GridComputePipe && MipComputePipe && !DxvkCompute::KeptOnD3D9("Occlusion");
	}

	// Lazy allocation on first frame Occlusion is active (saves all GPU/sysmem memory when Occlusion = 0).
	inline bool EnsureResources(IDirect3DDevice9* d) {
		if (ResourcesReady) return true;
		if (ResourcesAttempted || !d || ScreenW == 0 || ScreenH == 0) return false;
		ResourcesAttempted = true;
		GridW = (ScreenW + 7) / 8; GridH = (ScreenH + 7) / 8;
		UINT totalElems = 0;
		MipLayout layout[kLevels] = {};
		ComputeMipLayout(GridW, GridH, layout, &totalElems);
		const UINT cpuWMax = GridW > kMaxCpuW ? (GridW + 1) / 2 : GridW;
		const UINT cpuHMax = GridW > kMaxCpuW ? (GridH + 1) / 2 : GridH;
		CpuWMax = cpuWMax;
		CpuHMax = cpuHMax;

		// Try DXVK compute + async readback first
		if (DxvkCompute::Available() && DxvkCompute::HasSpirv("OcclusionGrid") && DxvkCompute::HasSpirv("OcclusionHizMip") && !DxvkCompute::KeptOnD3D9("Occlusion")) {
			ID3D9NvrExt* ext = DxvkCompute::Extension();
			if (ext && SUCCEEDED(ext->QueryInterface(__uuidof(ID3D9NvrExtReadback), (void**)&ReadbackExt)) && ReadbackExt) {
				static const NVR_EXT_BINDING_DESC kGridBind[] = {
					{ 1, 0, NVR_EXT_BIND_SAMPLED_IMAGE,  0, NVR_EXT_VIEW_2D, FALSE, 0 },
					{ 1, 1, NVR_EXT_BIND_SAMPLED_IMAGE,  1, NVR_EXT_VIEW_2D, FALSE, 0 },
					{ 1, 2, NVR_EXT_BIND_SAMPLED_IMAGE,  2, NVR_EXT_VIEW_2D, FALSE, 0 },
					{ 2, 0, NVR_EXT_BIND_STORAGE_BUFFER, 0, NVR_EXT_VIEW_2D, TRUE,  0 },
					{ 2, 1, NVR_EXT_BIND_STORAGE_BUFFER, 1, NVR_EXT_VIEW_2D, TRUE,  0 },
				};
				static const NVR_EXT_BINDING_DESC kMipBind[] = {
					{ 2, 0, NVR_EXT_BIND_STORAGE_BUFFER, 0, NVR_EXT_VIEW_2D, TRUE, 0 },
				};
				GridComputePipe = DxvkCompute::CreatePipeline("OcclusionGrid", kGridBind, _countof(kGridBind), 32, false);
				MipComputePipe = DxvkCompute::CreatePipeline("OcclusionHizMip", kMipBind, _countof(kMipBind), 32, false);
				bool okCompute = GridComputePipe && MipComputePipe;
				for (int i = 0; okCompute && i < 2; i++) {
					GpuHizBuf[i] = DxvkCompute::CreateBufferNoFail(totalElems * 8u, NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_SRC, "OcclusionHiZ");
					okCompute = GpuHizBuf[i] != nullptr;
				}
				if (okCompute) {
					GpuAllBuf = DxvkCompute::CreateBufferNoFail(GridW * GridH * 4u, NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_SRC, "OcclusionAll");
					okCompute = GpuAllBuf != nullptr;
				}
				for (int i = 0; okCompute && i < 4; i++) {
					okCompute = SUCCEEDED(ReadbackExt->CreateReadbackBuffer(cpuWMax * cpuHMax * 8u, "OcclusionRB", &RbBuf[i])) && RbBuf[i] != nullptr &&
						SUCCEEDED(ReadbackExt->CreateReadbackBuffer(GridW * GridH * 4u, "OcclusionAllRB", &RbAllBuf[i])) && RbAllBuf[i] != nullptr;
				}
				if (okCompute) {
					Src.assign(cpuWMax * cpuHMax * 2, kNothing);
					Prev.assign(cpuWMax * cpuHMax * 2, kNothing);
					SrcAll.assign(cpuWMax * cpuHMax, kNothing);
					Half.assign(cpuWMax * cpuHMax * 2, kNothing);
					PrevHalf.assign(cpuWMax * cpuHMax * 2, kNothing);
					PrevReproj.assign(cpuWMax * cpuHMax, kNothing);
					PrevReprojSet.assign(cpuWMax * cpuHMax, 0);
					TmpRb.assign(cpuWMax * cpuHMax * 2, kNothing);
					TmpRbAll.assign(GridW * GridH, kNothing);
					UINT w = GridW, h = GridH;
					for (int k = 0; k < kLevels; k++) { Level[k].assign(w * h, kNothing); w = (w + 1) / 2; h = (h + 1) / 2; }
					LevelSet.assign(GridW * GridH, 0);
					ResourcesReady = true;
					Logger::Log("UNOFFICIAL Occlusion: compute Hi-Z %ux%u (%u levels, async readback <= %u wide)", GridW, GridH, kLevels, kMaxCpuW);
					return true;
				}
				ComputeFailed = true;
				ReleaseResources();
				ResourcesAttempted = true;
			}
		}

		// D3D9 fallback resources (native D3D9 / stock DXVK)
		if (!GridPass) { GridFailed = true; return false; }
		bool ok = true;
		for (int i = 0; ok && i < 4; i++)
			ok = SUCCEEDED(d->CreateTexture(GridW, GridH, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A32B32G32R32F, D3DPOOL_DEFAULT, &GridTexture[i], NULL)) &&
				SUCCEEDED(GridTexture[i]->GetSurfaceLevel(0, &GridSurface[i])) &&
				SUCCEEDED(d->CreateOffscreenPlainSurface(GridW, GridH, D3DFMT_A32B32G32R32F, D3DPOOL_SYSTEMMEM, &GridSys[i], NULL));
		for (int i = 0; ok && i < 4; i++) if (FAILED(d->CreateQuery(D3DQUERYTYPE_EVENT, &Ring[i].done))) Ring[i].done = nullptr;
		if (!ok) {
			GridFailed = true;
			ReleaseResources();
			Logger::Log("[ERROR] UNOFFICIAL Occlusion: could not make its %ux%u G32R32F grid and copies: occlusion culling off", GridW, GridH);
			return false;
		}
		Src.assign(GridW * GridH * 2, kNothing);
		Prev.assign(GridW * GridH * 2, kNothing);
		SrcAll.assign(GridW * GridH, kNothing);
		Half.assign(GridW * GridH * 2, kNothing);
		PrevHalf.assign(GridW * GridH * 2, kNothing);
		PrevReproj.assign(GridW * GridH, kNothing);
		PrevReprojSet.assign(GridW * GridH, 0);
		UINT w = GridW, h = GridH;
		for (int k = 0; k < kLevels; k++) { Level[k].assign(w * h, kNothing); w = (w + 1) / 2; h = (h + 1) / 2; }
		LevelSet.assign(GridW * GridH, 0);
		ResourcesReady = true;
		Logger::Log("UNOFFICIAL Occlusion: D3D9 grid %ux%u (8 x 8 pixel cells at %ux%u; read back at most %u wide), a ring of 4; %s", GridW, GridH, ScreenW, ScreenH, kMaxCpuW,
			DelayedCopy ? "native D3D9: each grid is copied 2 frames after it is drawn" : "DXVK: each grid is copied the frame it is drawn");
		return true;
	}

	inline ID3D9NvrExtBuffer* EnsureDummyHizBuf() {
		if (DummyHizBuf) return DummyHizBuf;
		if (!DxvkCompute::Available()) return nullptr;
		DummyHizBuf = DxvkCompute::CreateBufferNoFail(64, NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "OcclusionDummyHiZ");
		if (DummyHizBuf) {
			UInt32 zeros[16] = {};
			DxvkCompute::Extension()->UpdateBuffer(DummyHizBuf, 0, sizeof(zeros), zeros);
		}
		return DummyHizBuf;
	}

	// ShaderManager::Initialize: load the D3D9 fallback grid shader cleanly.
	inline void LoadShaders() {
		if (GridFailed || GridPass) return;
		static D3DXMACRO none[1] = { { NULL, NULL } };
		ShaderTemplate tmpl = {};
		tmpl.Name = "OcclusionGrid";
		GridPass = (ShaderRecordPixel*)ShaderRecord::LoadShader("OcclusionGrid.pso", NULL, tmpl, "Occlusion\\", none);
		if (!GridPass) { GridFailed = true; Logger::Log("[ERROR] UNOFFICIAL Occlusion: the grid pass (Shaders\\OcclusionGrid.hlsl) did not load: occlusion culling off"); }
	}

	inline void* CurrentPlace() {
		if (!Player || !Player->parentCell) return nullptr;
		return Player->parentCell->IsInterior() ? (void*)Player->parentCell : (void*)Player->GetWorldSpace();
	}

	inline int ReadMode() {
		if (Faulted || ExternalConflict) return 0;
		const int m = TheSettingManager ? TheSettingManager->GetSettingI(kSection, "Occlusion") : 0;
		if (m < 1 || m > 2) return 0;
		if (GridFailed && ComputeFailed) return 0;
		return m;
	}

	// Exposed to GpuGrass.cpp: returns previous frame's GPU Hi-Z buffer and camera basis.
	struct GpuHizInfo {
		bool active;
		ID3D9NvrExtBuffer* buf;
		View prevView;
		float camDelta[3];	// curCam - prevCam (rel_prev = rel_cur + camDelta)
		UINT rectW, rectH;
		MipLayout lvl[kLevels];
	};
	inline bool GetPrevGpuHiz(const double curEye[3], GpuHizInfo& out) {
		out = {};
		out.buf = EnsureDummyHizBuf();
		if (Mode != 1 || GpuHizLatest < 0) return false;
		const GpuHizSnapshot& snap = GpuHizSnap[GpuHizLatest];
		const UInt32 f = DeferredDepth::FrameNumber();
		if (!snap.valid || !GpuHizBuf[snap.bufIdx] || f - snap.frame > 2 || snap.place != CurrentPlace()) return false;
		const float dx = (float)curEye[0] - snap.view.pos[0], dy = (float)curEye[1] - snap.view.pos[1], dz = (float)curEye[2] - snap.view.pos[2];
		if (dx * dx + dy * dy + dz * dz > 200.0f * 200.0f) return false;
		out.active = true;
		out.buf = GpuHizBuf[snap.bufIdx];
		out.prevView = snap.view;
		out.camDelta[0] = dx; out.camDelta[1] = dy; out.camDelta[2] = dz;
		out.rectW = snap.rectW; out.rectH = snap.rectH;
		memcpy(out.lvl, snap.lvl, sizeof(out.lvl));
		return true;
	}

	// Render.cpp DeferredSpan, right after DeferredDepth::AtSpanEnd.
	inline void AtDepth(IDirect3DDevice9* d) {
		const UInt32 f = DeferredDepth::FrameNumber();
		if (Mode == 0 || !Now.valid || NowFrame != f || GridFrame == f) return;
		if (!DeferredDepth::EnsureLinear(d)) return;
		if (!EnsureResources(d)) return;
		GridFrame = f;
		Copy& slot = Ring[f & 3];
		unsigned rectW = DeferredDepth::Width, rectH = DeferredDepth::Height;
		RenderRect::SceneRenderSize(false, false, DeferredDepth::Width, DeferredDepth::Height, rectW, rectH);
		const UINT w = (std::min)(((UINT)rectW + 7) / 8, GridW), h = (std::min)(((UINT)rectH + 7) / 8, GridH);

		if (UseComputePath()) {
			void* curPlace = CurrentPlace();
			// Reuse previous frame's Hi-Z pyramid when camera & viewport are stationary (refresh every 16 frames for moving doors/props)
			if (!DebugOverlay && !IsWorkerBusy() && GpuHizLatest >= 0 && GpuHizSnap[GpuHizLatest].valid &&
				GpuHizSnap[GpuHizLatest].place == curPlace &&
				rectW == LastHizRectW && rectH == LastHizRectH &&
				(f - LastFullHizFrame) < 16u && ViewsMatch(Now, GpuHizSnap[GpuHizLatest].view) &&
				SrcValid && SrcPlace == curPlace && ViewsMatch(Now, SrcView)) {
				GpuHizSnap[GpuHizLatest].frame = f;
				SrcFrame = f;
				S.gridFrames += 1;
				return;
			}
			ID3D9NvrExt* ext = DxvkCompute::Extension();
			const int cur = GpuHizCur;
			GpuHizCur ^= 1;
			MipLayout lvl[kLevels] = {};
			ComputeMipLayout(w, h, lvl);
			IDirect3DTexture9* normals = CapturedNormals::Texture;
			IDirect3DTexture9* material = CapturedNormals::MaterialTexture;
			const bool wantAll = GpuTimer::Enabled != 0;

			bool ok = true;
			{
				static GpuTimer timer("Occlusion Hi-Z compute");
				GpuProfileScope gpu(timer, d);
				struct { UInt32 size[4]; UInt32 params[4]; } push0 = {
					{ rectW, rectH, w, h },
					{ (normals ? 1u : 0u) | (wantAll ? 2u : 0u) | (material ? 4u : 0u), 0, 0, 0 }
				};
				const NVR_EXT_RESOURCE_BINDING b0[] = {
					{ 0, NVR_EXT_BIND_SAMPLED_IMAGE,  DeferredDepth::LinearTexture, 0, 0, 0, FALSE },
					{ 1, NVR_EXT_BIND_SAMPLED_IMAGE,  normals ? normals : DeferredDepth::LinearTexture, 0, 0, 0, FALSE },
					{ 2, NVR_EXT_BIND_SAMPLED_IMAGE,  material ? material : DeferredDepth::LinearTexture, 0, 0, 0, FALSE },
					{ 0, NVR_EXT_BIND_STORAGE_BUFFER, GpuHizBuf[cur], 0, 0, 0, FALSE },
					{ 1, NVR_EXT_BIND_STORAGE_BUFFER, GpuAllBuf,      0, 0, 0, FALSE },
				};
				NVR_EXT_DISPATCH_DESC d0 = {};
				d0.pPipeline = GridComputePipe;
				d0.BindingCount = _countof(b0);
				d0.pBindings = b0;
				d0.GroupsX = w; d0.GroupsY = h; d0.GroupsZ = 1;
				d0.pPushData = &push0; d0.PushDataSize = sizeof(push0);
				ok = SUCCEEDED(ext->Dispatch(&d0));

				const NVR_EXT_RESOURCE_BINDING bm[] = {
					{ 0, NVR_EXT_BIND_STORAGE_BUFFER, GpuHizBuf[cur], 0, 0, 0, FALSE },
				};
				for (int L = 1; ok && L < kLevels; L++) {
					struct { UInt32 src[4]; UInt32 dst[4]; } pm = {
						{ lvl[L - 1].off, lvl[L - 1].w, lvl[L - 1].h, 0 },
						{ lvl[L].off,     lvl[L].w,     lvl[L].h,     0 }
					};
					NVR_EXT_DISPATCH_DESC dm = {};
					dm.pPipeline = MipComputePipe;
					dm.BindingCount = 1;
					dm.pBindings = bm;
					dm.GroupsX = (lvl[L].w + 7) / 8; dm.GroupsY = (lvl[L].h + 7) / 8; dm.GroupsZ = 1;
					dm.pPushData = &pm; dm.PushDataSize = sizeof(pm);
					ok = SUCCEEDED(ext->Dispatch(&dm));
				}
			}

			if (!ok) {
				ComputeFailed = true;
				Logger::Log("[WARNING] UNOFFICIAL Occlusion: compute Hi-Z dispatch failed; falling back to D3D9 grid");
				return;
			}

			GpuHizSnapshot& snap = GpuHizSnap[cur];
			snap.valid = true; snap.bufIdx = cur; snap.frame = f; snap.view = Now; snap.place = CurrentPlace();
			snap.rectW = rectW; snap.rectH = rectH;
			memcpy(snap.lvl, lvl, sizeof(lvl));
			GpuHizLatest = cur;
			LastFullHizFrame = f;
			LastHizRectW = rectW;
			LastHizRectH = rectH;

			const int cpuL = (w > CpuWMax || h > CpuHMax) ? 1 : 0;
			const UINT cpuW = lvl[cpuL].w, cpuH = lvl[cpuL].h;
			const UINT cpuBytes = cpuW * cpuH * 8u;
			const UINT rbSlot = f & 3;
			LARGE_INTEGER t0; QueryPerformanceCounter(&t0);
			bool rbOk = SUCCEEDED(ReadbackExt->CopyToReadback(RbBuf[rbSlot], 0, GpuHizBuf[cur], lvl[cpuL].off * 8u, cpuBytes));
			if (rbOk && wantAll) rbOk = SUCCEEDED(ReadbackExt->CopyToReadback(RbAllBuf[rbSlot], 0, GpuAllBuf, 0, w * h * 4u));
			S.copyMs += MsSince(t0);
			S.gridFrames += 1;

			Copy& c = Ring[rbSlot];
			c.drawn = false; c.isCompute = true; c.hasAll = wantAll;
			c.waiting = rbOk; c.frame = f; c.copyFrame = f;
			c.w = w; c.h = h; c.cpuW = cpuW; c.cpuH = cpuH; c.cpuBytes = cpuBytes;
			c.view = Now; c.place = snap.place;
			return;
		}

		if (!GridSurface[0] || !GridPass) return;
		{
			static GpuTimer timer("Occlusion grid");
			GpuProfileScope gpu(timer, d);
			DeferredDepth::SavedState saved(d);
			d->SetDepthStencilSurface(nullptr);
			d->SetRenderTarget(0, GridSurface[f & 3]);
			const D3DVIEWPORT9 vp = { 0, 0, w, h, 0.0f, 1.0f };
			d->SetViewport(&vp);
			d->SetPixelShader(GridPass->ShaderHandle);
			d->SetTexture(0, DeferredDepth::LinearTexture);
			DeferredDepth::PointStates(d, 0);
			IDirect3DTexture9* normals = CapturedNormals::Texture;
			d->SetTexture(1, normals);
			DeferredDepth::PointStates(d, 1);
			const float c0[4] = { (float)rectW, (float)rectH, 1.0f / (float)DeferredDepth::Width, 1.0f / (float)DeferredDepth::Height };
			const float c1[4] = { 8.0f, 8.0f, normals ? 1.0f : 0.0f, 0.0f };
			d->SetPixelShaderConstantF(0, c0, 1);
			d->SetPixelShaderConstantF(1, c1, 1);
			DeferredDepth::Quad(d, (float)w, (float)h);
		}
		slot.drawn = true; slot.waiting = false; slot.isCompute = false; slot.hasAll = true;
		slot.frame = f; slot.w = w; slot.h = h; slot.view = Now; slot.place = CurrentPlace();
		S.gridFrames += 1;
		Copy& c = DelayedCopy ? Ring[(f - 2) & 3] : slot;
		if (!c.drawn || (DelayedCopy && c.frame != f - 2)) return;
		LARGE_INTEGER t0; QueryPerformanceCounter(&t0);
		const HRESULT hr = d->GetRenderTargetData(GridSurface[c.frame & 3], GridSys[c.frame & 3]);
		S.copyMs += MsSince(t0);
		c.drawn = false;
		c.waiting = SUCCEEDED(hr);
		c.copyFrame = f;
		if (c.waiting && c.done) c.done->Issue(D3DISSUE_END);
	}

	inline void ReadBack(UInt32 f) {
		int order[4] = { -1, -1, -1, -1 }, n = 0;
		for (int i = 0; i < 4; i++) if (Ring[i].waiting && Ring[i].frame < f) order[n++] = i;
		for (int a = 0; a < n; a++) for (int b = a + 1; b < n; b++) if (Ring[order[b]].frame > Ring[order[a]].frame) { const int t = order[a]; order[a] = order[b]; order[b] = t; }
		for (int k = 0; k < n; k++) {
			const int slotIdx = order[k];
			Copy& c = Ring[slotIdx];
			if (c.isCompute) {
				if (!ReadbackExt || !RbBuf[slotIdx]) { c.waiting = false; continue; }
				if (f - c.copyFrame < 1u) continue;
				const HRESULT hr = ReadbackExt->TryReadback(RbBuf[slotIdx], 0, c.cpuBytes, TmpRb.data());
				if (hr == S_FALSE) { S.late += 1; continue; }
				if (FAILED(hr)) { c.waiting = false; continue; }
				bool allOk = false;
				if (c.hasAll && GpuTimer::Enabled && RbAllBuf[slotIdx]) {
					allOk = ReadbackExt->TryReadback(RbAllBuf[slotIdx], 0, c.w * c.h * 4u, TmpRbAll.data()) == S_OK;
				}
				if (SrcValid) {
					Prev.swap(Src); PrevW = SrcW; PrevH = SrcH; PrevView = SrcView;
					PrevFrame = SrcFrame; PrevPlace = SrcPlace; PrevValid = true;
				}
				SrcW = c.cpuW; SrcH = c.cpuH;
				memcpy(Src.data(), TmpRb.data(), c.cpuBytes);
				if (allOk) {
					if (c.cpuW == c.w && c.cpuH == c.h && (size_t)c.w * c.h <= SrcAll.size()) memcpy(SrcAll.data(), TmpRbAll.data(), c.w * c.h * 4u);
					else {
						for (UINT y = 0; y < SrcH; y++) {
							const float* r0 = TmpRbAll.data() + (y * 2) * c.w;
							const float* r1 = TmpRbAll.data() + (std::min)(y * 2 + 1, c.h - 1) * c.w;
							float* all = &SrcAll[y * SrcW];
							for (UINT x = 0; x < SrcW; x++) {
								const UINT x0 = x * 2, x1 = (std::min)(x0 + 1, c.w - 1);
								all[x] = (std::max)((std::max)(r0[x0], r0[x1]), (std::max)(r1[x0], r1[x1]));
							}
						}
					}
				} else {
					for (UINT i = 0; i < SrcW * SrcH; i++) SrcAll[i] = Src[i * 2];
				}
				SrcView = c.view; SrcFrame = c.frame; SrcValid = true; SrcPlace = c.place;
				SrcMinNear = 1.0e30f;
				for (UINT q = 0; q < SrcW * SrcH; q++) SrcMinNear = (std::min)(SrcMinNear, Src[q * 2 + 1]);
				for (int i = 0; i < 4; i++) if (Ring[i].waiting && Ring[i].frame <= c.frame) Ring[i].waiting = false;
				return;
			}

			if (!GridSys[slotIdx]) { c.waiting = false; continue; }
			if (f - c.copyFrame < (DelayedCopy ? 1u : 2u)) continue;
			if (c.done && c.done->GetData(NULL, 0, 0) != S_OK) { S.late += 1; continue; }
			D3DLOCKED_RECT lock = {};
			LARGE_INTEGER tl; QueryPerformanceCounter(&tl);
			const HRESULT hr = GridSys[slotIdx]->LockRect(&lock, NULL, D3DLOCK_READONLY | D3DLOCK_DONOTWAIT);
			const double lockMs = MsSince(tl);
			if (lockMs > 2.0 && SlowLockLogs < 20) {
				SlowLockLogs++;
				Logger::Log("[WARNING] UNOFFICIAL Occlusion: the grid copy's lock took %.2f ms (frame %u, the copy %u frames old, result %08lX)", lockMs, f, f - c.frame, hr);
			}
			if (hr == D3DERR_WASSTILLDRAWING) { S.late += 1; continue; }
			if (FAILED(hr)) { c.waiting = false; continue; }
			if (SrcValid) {
				Prev.swap(Src); PrevW = SrcW; PrevH = SrcH; PrevView = SrcView;
				PrevFrame = SrcFrame; PrevPlace = SrcPlace; PrevValid = true;
			}
			if (c.w <= kMaxCpuW) {
				SrcW = c.w; SrcH = c.h;
				for (UINT y = 0; y < SrcH; y++) {
					const float* r = (const float*)((const char*)lock.pBits + y * lock.Pitch);
					float* out = &Src[y * SrcW * 2];
					float* all = &SrcAll[y * SrcW];
					for (UINT x = 0; x < SrcW; x++) { out[x * 2] = r[x * 4]; out[x * 2 + 1] = r[x * 4 + 1]; all[x] = r[x * 4 + 2]; }
				}
			}
			else {
				SrcW = (c.w + 1) / 2; SrcH = (c.h + 1) / 2;
				for (UINT y = 0; y < SrcH; y++) {
					const float* r0 = (const float*)((const char*)lock.pBits + (y * 2) * lock.Pitch);
					const float* r1 = (const float*)((const char*)lock.pBits + (std::min)(y * 2 + 1, c.h - 1) * lock.Pitch);
					float* out = &Src[y * SrcW * 2];
					float* all = &SrcAll[y * SrcW];
					for (UINT x = 0; x < SrcW; x++) {
						const UINT x0 = x * 2, x1 = (std::min)(x0 + 1, c.w - 1);
						out[x * 2] = (std::max)((std::max)(r0[x0 * 4], r0[x1 * 4]), (std::max)(r1[x0 * 4], r1[x1 * 4]));
						out[x * 2 + 1] = (std::min)((std::min)(r0[x0 * 4 + 1], r0[x1 * 4 + 1]), (std::min)(r1[x0 * 4 + 1], r1[x1 * 4 + 1]));
						all[x] = (std::max)((std::max)(r0[x0 * 4 + 2], r0[x1 * 4 + 2]), (std::max)(r1[x0 * 4 + 2], r1[x1 * 4 + 2]));
					}
				}
			}
			GridSys[slotIdx]->UnlockRect();
			SrcView = c.view; SrcFrame = c.frame; SrcValid = true; SrcPlace = c.place;
			SrcMinNear = 1.0e30f;
			for (UINT q = 0; q < SrcW * SrcH; q++) SrcMinNear = (std::min)(SrcMinNear, Src[q * 2 + 1]);
			for (int i = 0; i < 4; i++) if (Ring[i].waiting && Ring[i].frame <= c.frame) Ring[i].waiting = false;
			return;
		}
	}

	inline void LevelSizes(UINT W, UINT H) {
		UINT w = W, h = H;
		for (int k = 0; k < kLevels; k++) { LevelW[k] = w; LevelH[k] = h; w = (w + 1) / 2; h = (h + 1) / 2; }
	}
	inline void BuildMips() {
		for (int L = 1; L < kLevels; L++) {
			const float* a = Level[L - 1].data();
			float* b = Level[L].data();
			const UINT aw = LevelW[L - 1], ah = LevelH[L - 1], bw = LevelW[L], bh = LevelH[L];
			for (UINT y = 0; y < bh; y++) {
				const float* r0 = a + (y * 2) * aw;
				const float* r1 = a + (std::min)(y * 2 + 1, ah - 1) * aw;
				for (UINT x = 0; x < bw; x++) {
					const UINT x0 = x * 2, x1 = (std::min)(x0 + 1, aw - 1);
					b[y * bw + x] = (std::max)((std::max)(r0[x0], r0[x1]), (std::max)(r1[x0], r1[x1]));
				}
			}
		}
	}
	inline void SetProjection(const View& v) {
		TestView = v;
		const float fu = (float)LevelW[0] / (v.r - v.l), fv = (float)LevelH[0] / (v.t - v.b);
		Su = fu; Ou = -v.l * fu; Sw = -fv; Ow = v.t * fv;
	}

	inline bool SameView(const View& a, const View& b) {
		const float dx = a.pos[0] - b.pos[0], dy = a.pos[1] - b.pos[1], dz = a.pos[2] - b.pos[2];
		const float f = a.fwd[0] * b.fwd[0] + a.fwd[1] * b.fwd[1] + a.fwd[2] * b.fwd[2];
		const float u = a.up[0] * b.up[0] + a.up[1] * b.up[1] + a.up[2] * b.up[2];
		return dx * dx + dy * dy + dz * dz < 1.0e-4f && f > 0.9999995f && u > 0.9999995f && std::fabs(a.l - b.l) < 1.0e-5f && std::fabs(a.t - b.t) < 1.0e-5f;
	}
	inline void InPlace(bool* stableOut = nullptr) {
		LevelSizes(SrcW, SrcH);
		float* dst = Level[0].data();
		if (PrevValid && SrcFrame - PrevFrame <= 2 && PrevPlace == SrcPlace && PrevW == SrcW && PrevH == SrcH && SameView(PrevView, SrcView)) {
			for (UINT k = 0; k < SrcW * SrcH; k++) dst[k] = (std::max)(Src[k * 2], Prev[k * 2]);
			if (stableOut) *stableOut = true;
		}
		else {
			for (UINT k = 0; k < SrcW * SrcH; k++) dst[k] = Src[k * 2];
			if (stableOut) *stableOut = false;
		}
		BuildMips();
		SetProjection(SrcView);
		InGridView = true;
		{
			const float f = Now.fwd[0] * SrcView.fwd[0] + Now.fwd[1] * SrcView.fwd[1] + Now.fwd[2] * SrcView.fwd[2];
			const float u = Now.up[0] * SrcView.up[0] + Now.up[1] * SrcView.up[1] + Now.up[2] * SrcView.up[2];
			SameAim = f > 0.9999995f && u > 0.9999995f && std::fabs(Now.l - SrcView.l) < 1.0e-5f && std::fabs(Now.t - SrcView.t) < 1.0e-5f;
		}
	}

	inline void Halve(const float* in, UINT W, UINT H, float* out, UINT& w, UINT& h) {
		w = (W + 1) / 2; h = (H + 1) / 2;
		for (UINT y = 0; y < h; y++) {
			const float* r0 = in + (y * 2) * W * 2;
			const float* r1 = in + (std::min)(y * 2 + 1, H - 1) * W * 2;
			for (UINT x = 0; x < w; x++) {
				const UINT x0 = x * 2, x1 = (std::min)(x0 + 1, W - 1);
				out[(y * w + x) * 2] = (std::max)((std::max)(r0[x0 * 2], r0[x1 * 2]), (std::max)(r1[x0 * 2], r1[x1 * 2]));
				out[(y * w + x) * 2 + 1] = (std::min)((std::min)(r0[x0 * 2 + 1], r0[x1 * 2 + 1]), (std::min)(r1[x0 * 2 + 1], r1[x1 * 2 + 1]));
			}
		}
	}

	inline void ReprojectOne(const float* srcGrid, const View& s, UINT W, UINT H, float* dst, UInt8* set) {
		memset(set, 0, W * H);
		const View& v = Now;
		float ax[3][3], o[3];
		const float* src[3] = { s.side, s.up, s.fwd };
		for (int k = 0; k < 3; k++) {
			ax[k][0] = src[k][0] * v.side[0] + src[k][1] * v.side[1] + src[k][2] * v.side[2];
			ax[k][1] = src[k][0] * v.up[0] + src[k][1] * v.up[1] + src[k][2] * v.up[2];
			ax[k][2] = src[k][0] * v.fwd[0] + src[k][1] * v.fwd[1] + src[k][2] * v.fwd[2];
		}
		const float dp[3] = { s.pos[0] - v.pos[0], s.pos[1] - v.pos[1], s.pos[2] - v.pos[2] };
		for (int k = 0; k < 3; k++) {
			const float* a = k == 0 ? v.side : k == 1 ? v.up : v.fwd;
			o[k] = dp[0] * a[0] + dp[1] * a[1] + dp[2] * a[2];
		}
		const float zMin = v.n + 1.0f;
		const float su = (s.r - s.l) / (float)W, sv = (s.t - s.b) / (float)H;
		const float fu = (float)W / (v.r - v.l), fv = (float)H / (v.t - v.b);
		for (UINT j = 0; j < H; j++) {
			const float yr = s.t - ((float)j + 0.5f) * sv;
			const float rx0 = ax[0][0] * s.l + ax[1][0] * yr + ax[2][0], ry0 = ax[0][1] * s.l + ax[1][1] * yr + ax[2][1], rz0 = ax[0][2] * s.l + ax[1][2] * yr + ax[2][2];
			const float* row = srcGrid + j * W * 2;
			for (UINT i = 0; i < W; i++) {
				const float farZ = row[i * 2];
				const bool nothing = !(farZ < 1.0e29f);
				const float zz = nothing ? (std::min)(row[i * 2 + 1], 1.0e6f) : farZ;
				if (!(zz > 0.0f)) continue;
				const float xr = ((float)i + 0.5f) * su;
				const float pz = o[2] + zz * (rz0 + ax[0][2] * xr);
				if (pz < zMin) continue;
				const float px = o[0] + zz * (rx0 + ax[0][0] * xr), py = o[1] + zz * (ry0 + ax[0][1] * xr);
				const float iz = 1.0f / pz;
				const float u = (px * iz - v.l) * fu, w2 = (v.t - py * iz) * fv;
				if (!(u >= 0.0f && u < (float)W && w2 >= 0.0f && w2 < (float)H)) continue;
				const float value = nothing ? kNothing : pz;
				const float half = (std::min)(zz * iz, 5.0f) * 0.5f;
				if (half <= 0.5f) {
					const UINT k = (UINT)w2 * W + (UINT)u;
					if (!set[k] || value > dst[k]) dst[k] = value;
					set[k] = 1;
					continue;
				}
				const int x0 = (std::max)((int)std::floor(u - half + 0.001f), 0), x1 = (std::min)((int)std::floor(u + half - 0.001f), (int)W - 1);
				const int y0 = (std::max)((int)std::floor(w2 - half + 0.001f), 0), y1 = (std::min)((int)std::floor(w2 + half - 0.001f), (int)H - 1);
				for (int y = y0; y <= (std::max)(y0, y1); y++)
					for (int x = x0; x <= (std::max)(x0, x1); x++) {
						const UINT k = y * W + x;
						if (!set[k] || value > dst[k]) dst[k] = value;
						set[k] = 1;
					}
			}
		}
		// Tightened 1-cell hole fill: only bridge smooth continuous surfaces (0.5% and <= 6u span)
		for (UINT j = 0; j < H; j++)
			for (UINT i = 0; i < W; i++) {
				const UINT k = j * W + i;
				if (set[k]) continue;
				if (i == 0 || j == 0 || i + 1 == W || j + 1 == H || !set[k - 1] || !set[k + 1] || !set[k - W] || !set[k + W]) { dst[k] = kNothing; continue; }
				const float hi = (std::max)((std::max)(dst[k - 1], dst[k + 1]), (std::max)(dst[k - W], dst[k + W]));
				const float lo = (std::min)((std::min)(dst[k - 1], dst[k + 1]), (std::min)(dst[k - W], dst[k + W]));
				dst[k] = (hi < 1.0e29f && hi <= lo * 1.005f && (hi - lo) <= 6.0f) ? -hi : kNothing;
			}
		for (UINT k = 0; k < W * H; k++) if (dst[k] < 0.0f) dst[k] = -dst[k];
	}

	inline void Reproject(const float* srcGrid, const float* prevGridOrNull, UINT W, UINT H, float moved2) {
		LevelSizes(W, H);
		float* dst = Level[0].data();
		ReprojectOne(srcGrid, SrcView, W, H, dst, LevelSet.data());
		// While walking/turning slowly, also reproject Prev so moving doors / flashing signs never hide what is behind them.
		if (prevGridOrNull && PrevValid && SrcFrame - PrevFrame <= 3 && PrevPlace == SrcPlace && moved2 < 2500.0f) {
			ReprojectOne(prevGridOrNull, PrevView, W, H, PrevReproj.data(), PrevReprojSet.data());
			for (UINT k = 0; k < W * H; k++) {
				const float a = dst[k], b = PrevReproj[k];
				if (a >= 1.0e29f || b >= 1.0e29f) dst[k] = kNothing;
				else dst[k] = (a > b * 1.05f || b > a * 1.05f) ? kNothing : (std::max)(a, b);
			}
		}
		BuildMips();
		SetProjection(Now);
		InGridView = false;
	}

	// Pure, thread-safe occlusion test (reads only Level[], TestView, Projection constants).
	inline bool CoveredPure(const float (*c)[3], bool* outOffView = nullptr, float* outBounds = nullptr) {
		if (!Valid) return false;
		const View& v = TestView;
		const float zNear = v.n + 1.0f;

		const __m128 px0 = _mm_set_ps(c[3][0], c[2][0], c[1][0], c[0][0]);
		const __m128 py0 = _mm_set_ps(c[3][1], c[2][1], c[1][1], c[0][1]);
		const __m128 pz0 = _mm_set_ps(c[3][2], c[2][2], c[1][2], c[0][2]);
		const __m128 px1 = _mm_set_ps(c[7][0], c[6][0], c[5][0], c[4][0]);
		const __m128 py1 = _mm_set_ps(c[7][1], c[6][1], c[5][1], c[4][1]);
		const __m128 pz1 = _mm_set_ps(c[7][2], c[6][2], c[5][2], c[4][2]);

		const __m128 vpos0 = _mm_set1_ps(v.pos[0]), vpos1 = _mm_set1_ps(v.pos[1]), vpos2 = _mm_set1_ps(v.pos[2]);
		const __m128 d00 = _mm_sub_ps(px0, vpos0), d01 = _mm_sub_ps(py0, vpos1), d02 = _mm_sub_ps(pz0, vpos2);
		const __m128 d10 = _mm_sub_ps(px1, vpos0), d11 = _mm_sub_ps(py1, vpos1), d12 = _mm_sub_ps(pz1, vpos2);

		const __m128 fwd0 = _mm_set1_ps(v.fwd[0]), fwd1 = _mm_set1_ps(v.fwd[1]), fwd2 = _mm_set1_ps(v.fwd[2]);
		const __m128 z0 = _mm_add_ps(_mm_add_ps(_mm_mul_ps(d00, fwd0), _mm_mul_ps(d01, fwd1)), _mm_mul_ps(d02, fwd2));
		const __m128 z1 = _mm_add_ps(_mm_add_ps(_mm_mul_ps(d10, fwd0), _mm_mul_ps(d11, fwd1)), _mm_mul_ps(d12, fwd2));
		const __m128 vZNear = _mm_set1_ps(zNear);
		if (_mm_movemask_ps(_mm_or_ps(_mm_cmplt_ps(z0, vZNear), _mm_cmplt_ps(z1, vZNear))) != 0) return false;

		const __m128 vOne = _mm_set1_ps(1.0f);
		const __m128 iz0 = _mm_div_ps(vOne, z0), iz1 = _mm_div_ps(vOne, z1);

		const __m128 side0 = _mm_set1_ps(v.side[0]), side1 = _mm_set1_ps(v.side[1]), side2 = _mm_set1_ps(v.side[2]);
		const __m128 vSu = _mm_set1_ps(Su), vOu = _mm_set1_ps(Ou);
		const __m128 u0 = _mm_add_ps(_mm_mul_ps(_mm_mul_ps(_mm_add_ps(_mm_add_ps(_mm_mul_ps(d00, side0), _mm_mul_ps(d01, side1)), _mm_mul_ps(d02, side2)), iz0), vSu), vOu);
		const __m128 u1 = _mm_add_ps(_mm_mul_ps(_mm_mul_ps(_mm_add_ps(_mm_add_ps(_mm_mul_ps(d10, side0), _mm_mul_ps(d11, side1)), _mm_mul_ps(d12, side2)), iz1), vSu), vOu);

		const __m128 up0 = _mm_set1_ps(v.up[0]), up1 = _mm_set1_ps(v.up[1]), up2 = _mm_set1_ps(v.up[2]);
		const __m128 vSw = _mm_set1_ps(Sw), vOw = _mm_set1_ps(Ow);
		const __m128 w0 = _mm_add_ps(_mm_mul_ps(_mm_mul_ps(_mm_add_ps(_mm_add_ps(_mm_mul_ps(d00, up0), _mm_mul_ps(d01, up1)), _mm_mul_ps(d02, up2)), iz0), vSw), vOw);
		const __m128 w1 = _mm_add_ps(_mm_mul_ps(_mm_mul_ps(_mm_add_ps(_mm_add_ps(_mm_mul_ps(d10, up0), _mm_mul_ps(d11, up1)), _mm_mul_ps(d12, up2)), iz1), vSw), vOw);

		auto hmin4 = [](__m128 a, __m128 b) -> float {
			__m128 m = _mm_min_ps(a, b);
			m = _mm_min_ps(m, _mm_shuffle_ps(m, m, _MM_SHUFFLE(2, 3, 0, 1)));
			m = _mm_min_ps(m, _mm_shuffle_ps(m, m, _MM_SHUFFLE(1, 0, 3, 2)));
			return _mm_cvtss_f32(m);
		};
		auto hmax4 = [](__m128 a, __m128 b) -> float {
			__m128 m = _mm_max_ps(a, b);
			m = _mm_max_ps(m, _mm_shuffle_ps(m, m, _MM_SHUFFLE(2, 3, 0, 1)));
			m = _mm_max_ps(m, _mm_shuffle_ps(m, m, _MM_SHUFFLE(1, 0, 3, 2)));
			return _mm_cvtss_f32(m);
		};
		const float umin = hmin4(u0, u1), umax = hmax4(u0, u1);
		const float wmin = hmin4(w0, w1), wmax = hmax4(w0, w1);
		const float zmin = hmin4(z0, z1);

		const int W = (int)LevelW[0], H = (int)LevelH[0];
		if (umax < 0.0f || umin > (float)W || wmax < 0.0f || wmin > (float)H) { if (outOffView) *outOffView = true; return false; }
		if (InGridView && !SameAim && (umin < 0.0f || umax > (float)W || wmin < 0.0f || wmax > (float)H)) return false;
		if (outBounds) { outBounds[0] = umin; outBounds[1] = umax; outBounds[2] = wmin; outBounds[3] = wmax; }

		const float pad = Checking ? 0.5f : 1.0f;
		int i0 = (int)std::floor(umin - pad), i1 = (int)std::floor(umax + pad);
		int j0 = (int)std::floor(wmin - pad), j1 = (int)std::floor(wmax + pad);
		i0 = (std::max)(i0, 0); j0 = (std::max)(j0, 0); i1 = (std::min)(i1, W - 1); j1 = (std::min)(j1, H - 1);

		const float limit = Checking ? zmin - (2.0f + zmin * 0.001f) : InGridView ? zmin - (10.0f + zmin * 0.004f) : zmin - (20.0f + zmin * 0.008f);

		// Coarse-first early accept: at most 2x2 reads in coarse mip immediately proves occlusion if max < limit.
		int cL = 0;
		while (cL + 1 < kLevels && ((i1 >> cL) - (i0 >> cL) > 1 || (j1 >> cL) - (j0 >> cL) > 1)) cL++;
		{
			const float* cg = Level[cL].data();
			const UINT cw = LevelW[cL];
			bool coarseOk = true;
			for (int y = j0 >> cL; y <= (j1 >> cL) && coarseOk; y++)
				for (int x = i0 >> cL; x <= (i1 >> cL); x++)
					if (!(cg[y * cw + x] < limit)) { coarseOk = false; break; }
			if (coarseOk) return true;
		}

		// Finest level where span <= 16x16; test 4 corners first to early-reject visible boxes quickly.
		int L = 0;
		while (L + 1 < kLevels && ((i1 >> L) - (i0 >> L) > 15 || (j1 >> L) - (j0 >> L) > 15)) L++;
		const float* g = Level[L].data();
		const UINT lw = LevelW[L];
		const int cx0 = i0 >> L, cx1 = i1 >> L, cy0 = j0 >> L, cy1 = j1 >> L;
		if (cx1 > cx0 || cy1 > cy0) {
			if (!(g[cy0 * lw + cx0] < limit) || !(g[cy0 * lw + cx1] < limit) ||
				!(g[cy1 * lw + cx0] < limit) || !(g[cy1 * lw + cx1] < limit)) return false;
		}
		for (int y = cy0; y <= cy1; y++)
			for (int x = cx0; x <= cx1; x++)
				if (!(g[y * lw + x] < limit)) return false;
		return true;
	}

	inline bool IsWorkerBusy();
	inline void WaitGridReady();
	inline void WaitBatchDone();

	inline bool Covered(const float (*c)[3], float* outBounds = nullptr) {
		if (!Checking && GetCurrentThreadId() == MainThread && IsWorkerBusy()) WaitGridReady();
		if (!Valid) return false;
		S.tests += 1;
		bool offView = false;
		const bool res = CoveredPure(c, &offView, outBounds);
		if (offView) S.offView += 1;
		return res;
	}

	// ---- per node (SoA hash index -> flat contiguous Record vector) ----
	enum Kind : UInt8 { kNone = 0, kObject, kTree, kMoving, kLand, kGrass, kLod, kSkip };
	struct Record {
		void* key = nullptr;
		void* ref = nullptr;
		float pos[3] = {}, scale = 0.0f;
		float corner[8][3] = {};
		float mn[3] = {}, mx[3] = {};
		float half[3] = {};
		UInt32 lastFrame = 0;
		UInt32 lastTested = 0;
		float bound[4] = {};
		UInt32 workerFrame = 0;
		UInt16 geoms = 0;
		UInt8 streak = 0;
		UInt8 kind = kNone;
		UInt8 workerCovered = 0;
		bool actor = false, partial = false, animated = false;
	};
	constexpr UInt32 kEmptySlot = 0xFFFFFFFFu;
	struct Slot { void* key; UInt32 idx; };
	inline std::vector<Slot> Table;
	inline std::vector<Record> Records;
	inline UInt32 TableMask = 0, TableCount = 0;

	inline UInt32 Hash(void* key) { UInt32 h = (UInt32)key; h ^= h >> 16; h *= 0x7FEB352Du; h ^= h >> 15; h *= 0x846CA68Bu; h ^= h >> 16; return h; }
	inline void Rebuild(UInt32 capacity, UInt32 keepAfter) {
		if (GetCurrentThreadId() == MainThread && IsWorkerBusy()) WaitBatchDone();
		std::vector<Record> kept;
		kept.reserve(Records.size());
		for (Record& r : Records) if (r.key && r.lastFrame >= keepAfter) kept.push_back(r);
		Records.swap(kept);
		Table.assign(capacity, Slot{ nullptr, kEmptySlot });
		TableMask = capacity - 1; TableCount = 0;
		for (UInt32 rIdx = 0; rIdx < (UInt32)Records.size(); rIdx++) {
			void* k = Records[rIdx].key;
			UInt32 i = Hash(k) & TableMask;
			while (Table[i].idx != kEmptySlot) i = (i + 1) & TableMask;
			Table[i] = Slot{ k, rIdx };
			TableCount++;
		}
	}
	inline Record& Find(void* key, UInt32 h) {
		if (Table.empty()) Rebuild(8192, 0);
		UInt32 i = h & TableMask;
		while (true) {
			Slot& s = Table[i];
			if (s.key == key && s.idx != kEmptySlot) return Records[s.idx];
			if (s.idx == kEmptySlot) break;
			i = (i + 1) & TableMask;
		}
		if ((TableCount + 1) * 2 > Table.size()) {
			const UInt32 keep = NowFrame > 300 ? NowFrame - 300 : 0;
			Rebuild((UInt32)Table.size(), keep);
			if (TableCount * 3 > Table.size()) Rebuild((UInt32)Table.size() * 2, keep);
			return Find(key, h);
		}
		if (GetCurrentThreadId() == MainThread && IsWorkerBusy()) WaitBatchDone();
		const UInt32 idx = (UInt32)Records.size();
		Records.push_back(Record());
		Records[idx].key = key;
		Table[i].key = key; Table[i].idx = idx; TableCount++;
		return Records[idx];
	}
	inline Record* FindExisting(void* key) {
		if (Table.empty() || !key) return nullptr;
		for (UInt32 i = Hash(key) & TableMask;; i = (i + 1) & TableMask) {
			Slot& s = Table[i];
			if (s.idx == kEmptySlot) return nullptr;
			if (s.key == key) return &Records[s.idx];
		}
	}

	inline int VertexBudget = 0;
	constexpr int kVertexBudget = 150000;

	inline const float kCorner[8][3] = { {0,0,0}, {1,0,0}, {1,1,0}, {0,1,0}, {0,0,1}, {1,0,1}, {1,1,1}, {0,1,1} };
	inline void AxisCorners(const float* mn, const float* mx, float (*out)[3]) {
		for (int k = 0; k < 8; ++k) for (int i = 0; i < 3; ++i) out[k][i] = kCorner[k][i] ? mx[i] : mn[i];
	}
	inline void OrientedCorners(const float* rot, const float* org, const float* lmn, const float* lmx, float (*out)[3]) {
		for (int k = 0; k < 8; ++k) {
			const float l[3] = { kCorner[k][0] ? lmx[0] : lmn[0], kCorner[k][1] ? lmx[1] : lmn[1], kCorner[k][2] ? lmx[2] : lmn[2] };
			for (int i = 0; i < 3; ++i) out[k][i] = org[i] + rot[i * 3 + 0] * l[0] + rot[i * 3 + 1] * l[1] + rot[i * 3 + 2] * l[2];
		}
	}
	inline void ToLocal(const float* rot, const float* org, const float* p, float* out) {
		const float d[3] = { p[0] - org[0], p[1] - org[1], p[2] - org[2] };
		for (int i = 0; i < 3; ++i) out[i] = rot[0 * 3 + i] * d[0] + rot[1 * 3 + i] * d[1] + rot[2 * 3 + i] * d[2];
	}
	inline void TransformedBox(const float* m, const float* o, const float* a, const float* b, float* mn, float* mx) {
		const float c[3] = { (a[0] + b[0]) * 0.5f, (a[1] + b[1]) * 0.5f, (a[2] + b[2]) * 0.5f };
		const float e[3] = { (b[0] - a[0]) * 0.5f, (b[1] - a[1]) * 0.5f, (b[2] - a[2]) * 0.5f };
		for (int i = 0; i < 3; ++i) {
			const float* r = m + i * 3;
			const float ci = o[i] + r[0] * c[0] + r[1] * c[1] + r[2] * c[2];
			const float ei = std::fabs(r[0]) * e[0] + std::fabs(r[1]) * e[1] + std::fabs(r[2]) * e[2];
			mn[i] = ci - ei; mx[i] = ci + ei;
		}
	}
	inline float BoxVolume(const float* mn, const float* mx) { return (mx[0] - mn[0]) * (mx[1] - mn[1]) * (mx[2] - mn[2]); }
	inline float DistanceToBox(const float* p, const float* mn, const float* mx) {
		float d2 = 0.0f;
		for (int i = 0; i < 3; ++i) { const float v = p[i] < mn[i] ? mn[i] - p[i] : p[i] > mx[i] ? p[i] - mx[i] : 0.0f; d2 += v * v; }
		return std::sqrt(d2);
	}
	inline void CornerBox(const float (*c)[3], float* mn, float* mx) {
		for (int i = 0; i < 3; i++) mn[i] = mx[i] = c[0][i];
		for (int k = 1; k < 8; k++) for (int i = 0; i < 3; i++) { mn[i] = (std::min)(mn[i], c[k][i]); mx[i] = (std::max)(mx[i], c[k][i]); }
	}

	struct ModelBox { const float* verts; UInt16 count; float bound[4]; float mn[3], mx[3]; };
	inline std::unordered_map<void*, ModelBox> ModelBoxes;
	struct Shape {
		float mn[3], mx[3]; int geoms, visited; bool any;
		const float* rot; const float* org;
		float omn[3], omx[3], wmn[3], wmx[3]; bool tightAny, animated, partial, hasCulledChild;
	};
	inline bool ShapeModelBox(void* geo, float* mn, float* mx, Shape& s) {
		if (!IsKindOf(geo, Game::RTTI_NiTriBasedGeom) || At<void*>(geo, Game::Geo_SkinInstance)) return false;
		void* data = At<void*>(geo, Game::Geo_ModelData);
		if (!data) return false;
		const UInt16 n = At<UInt16>(data, Game::Data_Vertices);
		const float* v = At<const float*>(data, Game::Data_Vertex);
		if (!v || !n) return false;
		const float* bound = &At<float>(data, Game::Data_Bound);
		auto it = ModelBoxes.find(data);
		if (it != ModelBoxes.end() && it->second.verts == v && it->second.count == n && !memcmp(it->second.bound, bound, 16)) {
			for (int i = 0; i < 3; ++i) { mn[i] = it->second.mn[i]; mx[i] = it->second.mx[i]; }
			return true;
		}
		if (VertexBudget < n) { s.partial = true; return false; }
		VertexBudget -= n;
		for (int i = 0; i < 3; ++i) mn[i] = mx[i] = v[i];
		for (UInt32 k = 1; k < n; ++k)
			for (int i = 0; i < 3; ++i) { const float x = v[k * 3 + i]; if (x < mn[i]) mn[i] = x; if (x > mx[i]) mx[i] = x; }
		const float slack = bound[3] * 0.01f + 1.0f;
		for (int i = 0; i < 3; ++i)
			if (!(mn[i] >= bound[i] - bound[3] - slack) || !(mx[i] <= bound[i] + bound[3] + slack)) return false;
		if (ModelBoxes.size() > 50000) ModelBoxes.clear();
		ModelBox& e = ModelBoxes[data];
		e.verts = v; e.count = n; memcpy(e.bound, bound, 16);
		for (int i = 0; i < 3; ++i) { e.mn[i] = mn[i]; e.mx[i] = mx[i]; }
		return true;
	}
	inline void Grow(bool& any, float* mn, float* mx, const float* bmn, const float* bmx) {
		for (int i = 0; i < 3; ++i) { mn[i] = any ? (std::min)(mn[i], bmn[i]) : bmn[i]; mx[i] = any ? (std::max)(mx[i], bmx[i]) : bmx[i]; }
		any = true;
	}
	inline void WalkShapes(void* object, int depth, Shape& s) {
		if (!object || depth > 32 || ++s.visited > 4096) return;
		if (At<UInt32>(object, Game::Ni_Flags) & 1u) { s.hasCulledChild = true; return; }
		if (At<void*>(object, Game::Obj_Controllers)) s.animated = true;
		if (IsKindOf(object, Game::RTTI_NiNode)) {
			void** children = At<void**>(object, Game::Node_ChildBase);
			const UInt16 count = At<UInt16>(object, Game::Node_ChildSize);
			for (UInt16 i = 0; children && i < count; ++i) WalkShapes(children[i], depth + 1, s);
		}
		else if (IsKindOf(object, Game::RTTI_NiGeometry)) {
			++s.geoms;
			const float* b = At<const float*>(object, Game::Ni_WorldBound);
			if (!b || !(b[3] > 0.0f)) return;
			const float smn[3] = { b[0] - b[3], b[1] - b[3], b[2] - b[3] }, smx[3] = { b[0] + b[3], b[1] + b[3], b[2] + b[3] };
			Grow(s.any, s.mn, s.mx, smn, smx);
			if (!s.rot) return;
			float amn[3], amx[3], wmn[3], wmx[3], lmn[3], lmx[3];
			if (ShapeModelBox(object, amn, amx, s)) {
				const float* gr = &At<float>(object, Game::Ni_WorldRotate);
				const float* gt = &At<float>(object, Game::Ni_WorldTranslate);
				const float gs = At<float>(object, Game::Ni_WorldScale);
				float mw[9], ml[9], ol[3];
				for (int k = 0; k < 9; ++k) mw[k] = gr[k] * gs;
				for (int i = 0; i < 3; ++i)
					for (int j = 0; j < 3; ++j) ml[i * 3 + j] = s.rot[i] * mw[j] + s.rot[3 + i] * mw[3 + j] + s.rot[6 + i] * mw[6 + j];
				ToLocal(s.rot, s.org, gt, ol);
				TransformedBox(mw, gt, amn, amx, wmn, wmx);
				TransformedBox(ml, ol, amn, amx, lmn, lmx);
			}
			else {
				float c[3];
				ToLocal(s.rot, s.org, b, c);
				for (int i = 0; i < 3; ++i) { wmn[i] = smn[i]; wmx[i] = smx[i]; lmn[i] = c[i] - b[3]; lmx[i] = c[i] + b[3]; }
			}
			bool any = s.tightAny;
			Grow(any, s.wmn, s.wmx, wmn, wmx);
			Grow(s.tightAny, s.omn, s.omx, lmn, lmx);
		}
	}

	inline void BuildBox(void* node, const float* bound, Record& rec, bool tree) {
		S.boxesBuilt += 1;
		if (tree) {
			Shape s{};
			WalkShapes(node, 0, s);
			rec.geoms = (UInt16)(std::min)(s.geoms, 65535);
			const float reach = bound[3] * 1.2f + 32.0f;
			const float mn[3] = { bound[0] - reach, bound[1] - reach, bound[2] - reach }, mx[3] = { bound[0] + reach, bound[1] + reach, bound[2] + reach };
			AxisCorners(mn, mx, rec.corner);
			return;
		}
		const float* rot = &At<float>(node, Game::Ni_WorldRotate);
		const float* org = &At<float>(node, Game::Ni_WorldTranslate);
		bool rotation = true;
		for (int i = 0; i < 3 && rotation; ++i)
			for (int j = 0; j < 3; ++j) {
				const float d = rot[i] * rot[j] + rot[3 + i] * rot[3 + j] + rot[6 + i] * rot[6 + j];
				if (!(std::fabs(d - (i == j ? 1.0f : 0.0f)) < 0.001f)) { rotation = false; break; }
			}
		Shape s{};
		if (rotation) { s.rot = rot; s.org = org; }
		WalkShapes(node, 0, s);
		rec.geoms = (UInt16)(std::min)(s.geoms, 65535);
		rec.animated = s.animated || s.hasCulledChild;
		float mn[3], mx[3];
		for (int i = 0; i < 3; ++i) {
			const float lo = bound[i] - bound[3], hi = bound[i] + bound[3];
			mn[i] = s.any ? (std::max)(s.mn[i], lo) : lo;
			mx[i] = s.any ? (std::min)(s.mx[i], hi) : hi;
			if (mx[i] < mn[i]) { mn[i] = lo; mx[i] = hi; }
		}
		float volume = BoxVolume(mn, mx);
		bool oriented = false;
		float lmn[3], lmx[3];
		if (s.tightAny && !rec.animated && !s.partial) {
			float wmn[3], wmx[3], c[3];
			bool axisOk = true, localOk = true;
			ToLocal(rot, org, bound, c);
			for (int i = 0; i < 3; ++i) {
				const float extra = (i == 2 && (s.wmx[2] - s.wmn[2]) < 16.0f) ? kFlatPropExtraZ : 0.0f;
				wmn[i] = (std::max)(s.wmn[i], mn[i]) - kTightBoxMargin - extra; wmx[i] = (std::min)(s.wmx[i], mx[i]) + kTightBoxMargin + extra;
				lmn[i] = (std::max)(s.omn[i], c[i] - bound[3]) - kTightBoxMargin - extra; lmx[i] = (std::min)(s.omx[i], c[i] + bound[3]) + kTightBoxMargin + extra;
				axisOk = axisOk && wmn[i] <= wmx[i];
				localOk = localOk && lmn[i] <= lmx[i];
			}
			if (axisOk && BoxVolume(wmn, wmx) < volume) { for (int i = 0; i < 3; ++i) { mn[i] = wmn[i]; mx[i] = wmx[i]; } volume = BoxVolume(wmn, wmx); }
			if (localOk && BoxVolume(lmn, lmx) < volume * 0.98f) oriented = true;
		}
		if (oriented) OrientedCorners(rot, org, lmn, lmx, rec.corner);
		else AxisCorners(mn, mx, rec.corner);
		rec.partial = s.partial;
		if (!rec.geoms) rec.geoms = 1;
	}

	// Visible nodes are tested every 3rd frame (spread by precomputed hash), covered/hidden nodes every frame.
	inline bool TestDueHash(UInt32 h, const Record& rec) { return rec.streak > 0 || ((h + NowFrame) % 3u) == 0; }

	// ---- Dedicated Async Worker (Phase 1: grid reprojection + mips -> GridReady; Phase 2: static box batch -> BatchDone) ----
	namespace Worker {
		inline HANDLE Thread = nullptr, Go = nullptr, GridReady = nullptr, BatchDone = nullptr;
		inline volatile LONG Phase1Pending = 0, Busy = 0, StopFlag = 0;
		inline unsigned int ControlX87 = 0, ControlSse = 0;

		inline bool JobCanRun = false;
		inline bool JobInPlace = false;
		inline bool JobHalve = false;
		inline bool JobHasPrev = false;
		inline float JobMoved2 = 0.0f;
		inline UInt32 JobWorkCount = 0;
		inline UInt32 JobFrame = 0;

		// Worker output stats merged into S once in WaitBatchDone()
		inline bool ResStable = false;
		inline double ResReprojMs = 0.0, ResTests = 0.0, ResOffView = 0.0;

		inline void UseControlWords() {
			unsigned int ignored;
			__control87_2(ControlX87, _MCW_EM | _MCW_RC | _MCW_PC | _MCW_IC | _MCW_DN, &ignored, nullptr);
			__control87_2(ControlSse, _MCW_EM | _MCW_RC | _MCW_DN, nullptr, &ignored);
		}

		inline void RunJobBody(bool signalEvents) {
			ResStable = false; ResReprojMs = 0.0; ResTests = 0.0; ResOffView = 0.0;
			if (JobCanRun) {
				LARGE_INTEGER t1; QueryPerformanceCounter(&t1);
				if (JobInPlace) InPlace(&ResStable);
				else if (JobHalve) {
					UINT hw = 0, hh = 0;
					Halve(Src.data(), SrcW, SrcH, Half.data(), hw, hh);
					const float* prevH = nullptr;
					if (JobHasPrev) {
						UINT phw = 0, phh = 0;
						Halve(Prev.data(), PrevW, PrevH, PrevHalf.data(), phw, phh);
						if (phw == hw && phh == hh) prevH = PrevHalf.data();
					}
					Reproject(Half.data(), prevH, hw, hh, JobMoved2);
				} else {
					Reproject(Src.data(), JobHasPrev ? Prev.data() : nullptr, SrcW, SrcH, JobMoved2);
				}
				ResReprojMs = MsSince(t1);
				Valid = true;
			}
			if (signalEvents) { InterlockedExchange(&Phase1Pending, 0); SetEvent(GridReady); }

			if (JobCanRun && JobWorkCount > 0) {
				const UInt32 f = JobFrame;
				double tests = 0.0, off = 0.0;
				for (UInt32 i = 0; i < JobWorkCount; i++) {
					Record& rec = Records[i];
					if (rec.kind == kNone || rec.kind == kSkip || rec.kind == kMoving || rec.animated || rec.partial || !rec.geoms || (f - rec.lastFrame) > 2u) {
						continue;
					}
					if (!TestDueHash(Hash(rec.key), rec)) continue;
					if (DistanceToBox(Now.pos, rec.mn, rec.mx) < kNearDistance) { rec.workerCovered = 0; rec.workerFrame = f; continue; }
					tests += 1.0;
					bool ov = false;
					rec.workerCovered = CoveredPure(rec.corner, &ov) ? 1 : 0;
					rec.workerFrame = f;
					if (ov) off += 1.0;
				}
				ResTests = tests; ResOffView = off;
			}
			if (signalEvents) SetEvent(BatchDone);
		}

		inline bool RunJobBodyGuarded() {
			__try { RunJobBody(true); return true; }
			__except (EXCEPTION_EXECUTE_HANDLER) { return false; }
		}

		inline DWORD WINAPI Loop(void*) {
			for (;;) {
				if (WaitForSingleObject(Go, INFINITE) != WAIT_OBJECT_0) return 0;
				if (StopFlag) return 0;
				UseControlWords();
				if (!RunJobBodyGuarded()) {
					Faulted = true;
					Valid = false;
					Mode = 0;
					InterlockedExchange(&Phase1Pending, 0);
					Busy = 0;
					SetEvent(GridReady);
					SetEvent(BatchDone);
					Logger::Log("[ERROR] UNOFFICIAL Occlusion: an exception in the occlusion worker; occlusion culling is off for this session");
					return 0;
				}
			}
		}

		inline bool Ensure() {
			if (Thread) return true;
			Go = CreateEventA(nullptr, FALSE, FALSE, nullptr);
			GridReady = CreateEventA(nullptr, TRUE, TRUE, nullptr);
			BatchDone = CreateEventA(nullptr, TRUE, TRUE, nullptr);
			StopFlag = 0;
			if (Go && GridReady && BatchDone) Thread = CreateThread(nullptr, 256 * 1024, &Loop, nullptr, 0, nullptr);
			if (!Thread) {
				if (Go) { CloseHandle(Go); Go = nullptr; }
				if (GridReady) { CloseHandle(GridReady); GridReady = nullptr; }
				if (BatchDone) { CloseHandle(BatchDone); BatchDone = nullptr; }
				return false;
			}
			Logger::Log("UNOFFICIAL Occlusion: dedicated worker thread active");
			return true;
		}
	}

	inline bool IsWorkerBusy() { return Worker::Busy != 0; }

	inline void WorkerStop() {
		if (!Worker::Thread) return;
		if (Worker::Busy) { WaitForSingleObject(Worker::BatchDone, INFINITE); Worker::Busy = 0; Worker::Phase1Pending = 0; }
		Worker::StopFlag = 1;
		SetEvent(Worker::Go);
		WaitForSingleObject(Worker::Thread, 2000);
		CloseHandle(Worker::Thread); Worker::Thread = nullptr;
		CloseHandle(Worker::Go); Worker::Go = nullptr;
		CloseHandle(Worker::GridReady); Worker::GridReady = nullptr;
		CloseHandle(Worker::BatchDone); Worker::BatchDone = nullptr;
	}

	inline void WaitGridReady() {
		if (!Worker::Busy || !Worker::Phase1Pending) return;
		LARGE_INTEGER t0; QueryPerformanceCounter(&t0);
		WaitForSingleObject(Worker::GridReady, INFINITE);
		if (GpuTimer::Enabled) S.workerWaitMs += MsSince(t0);
	}

	inline void WaitBatchDone() {
		if (!Worker::Busy) return;
		LARGE_INTEGER t0; QueryPerformanceCounter(&t0);
		WaitForSingleObject(Worker::BatchDone, INFINITE);
		if (GpuTimer::Enabled) S.workerWaitMs += MsSince(t0);
		Worker::Busy = 0; Worker::Phase1Pending = 0;
		if (Worker::JobCanRun) {
			S.reprojectMs += Worker::ResReprojMs;
			if (Worker::ResStable) S.stableFrames += 1;
			if (Worker::JobInPlace) S.stillFrames += 1;
			S.validFrames += 1;
			S.age += Worker::JobFrame - SrcFrame;
			S.tests += Worker::ResTests;
			S.offView += Worker::ResOffView;
			S.workerJobs += 1;
		}
	}

	inline void CheckFalseCulls();
	inline void BeginMain(NiCamera* camera, bool again = false) {
		WaitBatchDone();
		const UInt32 f = DeferredDepth::FrameNumber();
		if (NowFrame == f && Now.valid && !again) return;
		Mode = ReadMode();
		DebugOverlay = TheSettingManager ? TheSettingManager->GetSettingI(kSection, "OcclusionDebug") : 0;
		UseWorker = TheSettingManager ? (TheSettingManager->GetSettingI(kSection, "OcclusionWorker") != 0) : true;
		NowFrame = f;
		Valid = false;
		if (Mode == 0 || !camera) { if (DebugOverlay) DebugBoxes[DebugReadIdx].clear(); Now.valid = false; return; }
		if (DebugOverlay && !again) {
			DebugReadIdx ^= 1;
			DebugBoxes[DebugReadIdx ^ 1].clear();
		}
		ReadCamera(camera, Now);
		if (!again) S.frames += 1;
		LARGE_INTEGER t0; QueryPerformanceCounter(&t0);
		const UInt32 before = SrcFrame;
		ReadBack(f);
		if (SrcValid && SrcFrame != before && (GpuTimer::Enabled || DebugOverlay)) CheckFalseCulls();
		{ const double ms = MsSince(t0); S.lockMs += ms; if (ms > S.lockMax) S.lockMax = ms; if (ms > 0.5) S.lockSlow += 1; }

		const bool samePlace = SrcPlace == CurrentPlace();
		if (SrcValid && !samePlace) S.placeChanged += 1;
		bool canRun = false, inPlace = false, halve = false, hasPrev = false;
		float moved2 = 0.0f;
		if (Now.valid && SrcValid && SrcView.valid && f - SrcFrame <= kMaxAge && samePlace) {
			const float dx = Now.pos[0] - SrcView.pos[0], dy = Now.pos[1] - SrcView.pos[1], dz = Now.pos[2] - SrcView.pos[2];
			moved2 = dx * dx + dy * dy + dz * dz;
			if (moved2 <= kMaxMove * kMaxMove) {
				canRun = true;
				const float parallax = std::sqrt(moved2) / (std::max)(SrcMinNear, 1.0f) * ((float)SrcW / (SrcView.r - SrcView.l));
				if (moved2 < 1.0f && parallax < 0.25f) inPlace = true;
				else {
					halve = SrcW > 128;
					hasPrev = PrevValid && SrcFrame - PrevFrame <= 3 && PrevPlace == SrcPlace && PrevW == SrcW && PrevH == SrcH;
				}
			}
		}

		Worker::JobCanRun = canRun;
		Worker::JobInPlace = inPlace;
		Worker::JobHalve = halve;
		Worker::JobHasPrev = hasPrev;
		Worker::JobMoved2 = moved2;
		Worker::JobFrame = f;
		Worker::JobWorkCount = (UseWorker && !again && canRun) ? (UInt32)Records.size() : 0u;

		if (UseWorker && !again && canRun && Worker::Ensure()) {
			unsigned int x87 = 0, sse = 0;
			__control87_2(0, 0, &x87, &sse);
			Worker::ControlX87 = x87; Worker::ControlSse = sse;
			ResetEvent(Worker::GridReady);
			ResetEvent(Worker::BatchDone);
			Worker::Phase1Pending = 1;
			Worker::Busy = 1;
			SetEvent(Worker::Go);
		} else {
			Worker::JobWorkCount = 0;
			Worker::RunJobBody(false);
			if (canRun) {
				S.reprojectMs += Worker::ResReprojMs;
				if (Worker::ResStable) S.stableFrames += 1;
				if (inPlace) S.stillFrames += 1;
				S.validFrames += 1;
				S.age += f - SrcFrame;
			}
		}
	}

	// ---- Sun shadow swept occlusion ----
	inline bool SweptCovered(void* node, const float* c, float r, const float* dir, float length) {
		if (!Valid && !Worker::Busy) return false;
		if (Mode == 0) return false;
		if (Worker::Busy && Worker::Phase1Pending) return false;
		if (!Valid) return false;
		if ((NowFrame - SrcFrame) > 2u || Worker::JobMoved2 > 1024.0f) return false; // skip when grid >2 frames stale or moved >32u^2
		LARGE_INTEGER t0; if (GpuTimer::Enabled) QueryPerformanceCounter(&t0);
		S.sunCasters += 1;
		const Record* rec = FindExisting(node);
		if (!rec || !rec->geoms || rec->kind == kMoving || rec->kind == kSkip || rec->kind == kNone || NowFrame - rec->lastFrame > 2 || rec->streak < 4) {
			if (GpuTimer::Enabled) S.sunMs += MsSince(t0);
			return false;
		}
		S.sunTight += 1;
		// First check the caster's tight OBB itself; stops early if even part of it is visible.
		if (!Covered(rec->corner)) {
			S.sunSelfSeen += 1;
			if (GpuTimer::Enabled) S.sunMs += MsSince(t0);
			return false;
		}
		float bmn[3], bmx[3];
		for (int i = 0; i < 3; i++) { bmn[i] = rec->mn[i]; bmx[i] = rec->mx[i]; }
		const int pieces = (std::max)(1, (std::min)(8, (int)std::ceil(length / (std::max)(2.0f * r, 1.0f))));
		bool covered = true;
		for (int k = 0; k < pieces && covered; k++) {
			float mn[3], mx[3], corner[8][3];
			const float a = length * (float)k / (float)pieces, b = length * (float)(k + 1) / (float)pieces;
			for (int i = 0; i < 3; i++) {
				const float p = dir[i] * a, q = dir[i] * b;
				mn[i] = bmn[i] + (std::min)(p, q) - 32.0f; mx[i] = bmx[i] + (std::max)(p, q) + 32.0f;
			}
			if (DistanceToBox(Now.pos, mn, mx) < kNearDistance) { covered = false; S.sunNear += 1; break; }
			AxisCorners(mn, mx, corner);
			covered = Covered(corner);
		}
		if (covered) S.sunHidden += 1;
		if (GpuTimer::Enabled) S.sunMs += MsSince(t0);
		return covered && Mode == 1;
	}

	// ---- Interior Lamp + Shadow Cube Culling ----
	struct LampRec { UInt32 lastFrame = 0, lastTested = 0; UInt8 streak = 0; bool hidden = false; };
	inline std::unordered_map<const void*, LampRec> LampTable;
	inline bool IsLampHidden(const void* light, const float pos[3], float radius) {
		if (!light || Mode != 1 || !(radius > 0.0f)) return false;
		if (Worker::Busy) WaitGridReady();
		if (!Valid) return false;
		LampRec& lr = LampTable[light];
		lr.lastFrame = NowFrame;
		if (lr.lastTested == NowFrame) return lr.hidden;
		if (lr.lastTested + 1 != NowFrame) lr.streak = 0;
		lr.lastTested = NowFrame;
		const float r = radius + 24.0f;
		const float mn[3] = { pos[0] - r, pos[1] - r, pos[2] - r }, mx[3] = { pos[0] + r, pos[1] + r, pos[2] + r };
		if (DistanceToBox(Now.pos, mn, mx) < kNearDistance) {
			lr.streak = 0; lr.hidden = false; return false;
		}
		float corner[8][3], bounds[4] = {};
		AxisCorners(mn, mx, corner);
		S.lampsTested += 1;
		const bool cov = Covered(corner, DebugOverlay ? bounds : nullptr);
		lr.streak = cov ? (UInt8)(std::min)((int)lr.streak + 1, 250) : 0;
		lr.hidden = lr.streak >= 2;
		if (lr.hidden) {
			S.lampsHidden += 1;
			if (DebugOverlay) PushDebugBox(bounds[0], bounds[1], bounds[2], bounds[3], 2);
		}
		return lr.hidden;
	}
	inline void NoteCubeSkipped() { S.lampCubesSkipped += 1; }

	inline std::vector<float> HiddenBoxes[4];
	inline UInt32 HiddenFrame[4] = {};
	inline bool Decide(Record& rec, bool covered, double& tested, double& hidden, const float* dbgBounds = nullptr) {
		const UInt8 needStreak = (rec.kind == kObject && rec.bound[3] > 0.0f && rec.bound[3] < 128.0f) ? 4u : 2u;
		if (rec.lastTested == NowFrame) return rec.streak >= needStreak && Mode == 1;
		if (rec.lastTested + 1 != NowFrame) rec.streak = 0;
		rec.lastTested = NowFrame;
		tested += 1;
		rec.streak = covered ? (UInt8)(std::min)(rec.streak + 1, 250) : 0;
		if (rec.streak >= needStreak && Mode == 1) {
			if (GpuTimer::Enabled || DebugOverlay) {
				std::vector<float>& v = HiddenBoxes[NowFrame & 3];
				if (HiddenFrame[NowFrame & 3] != NowFrame) { v.clear(); HiddenFrame[NowFrame & 3] = NowFrame; }
				v.insert(v.end(), &rec.corner[0][0], &rec.corner[0][0] + 24);
				v.push_back((float)rec.kind);
			}
			if (DebugOverlay) {
				float bounds[4] = {};
				if (dbgBounds) memcpy(bounds, dbgBounds, 16);
				else {
					bool ov = false;
					CoveredPure(rec.corner, &ov, bounds);
				}
				PushDebugBox(bounds[0], bounds[1], bounds[2], bounds[3], 0);
			}
		}
		const bool hide = rec.streak >= needStreak;
		if (hide) hidden += 1;
		return hide && Mode == 1;
	}

	inline UInt8 Classify(void* node, void* ref, bool tree, bool& actor) {
		const UInt8 refType = At<UInt8>(ref, Game::Form_Type);
		void* base = At<void*>(ref, Game::Ref_Base);
		const UInt8 baseType = base ? At<UInt8>(base, Game::Form_Type) : 0;
		const UInt32 mult = At<UInt32>(node, Game::Fade_MultType);
		actor = (refType == Game::kCharacter || refType == Game::kCreature);
		if (actor) return (ref == *(void**)Game::PlayerPtr || mult == Game::kLodBodyPart) ? kSkip : kMoving;
		if (baseType == Game::kDOOR || baseType == Game::kACTI || baseType == Game::kTACT || baseType == Game::kTERM) return kMoving;
		if ((refType >= Game::kMissile && refType <= Game::kFlame) || refType == Game::kContBeam || baseType == Game::kLIGH || baseType == Game::kPWAT ||
			mult == Game::kLodActors || mult == Game::kLodBodyPart || mult == Game::kLodMenu || mult == Game::kLodInvisible) return kSkip;
		return tree ? kTree : kObject;
	}

	inline bool CollectFade(void* node, bool tree) {
		void* ref = At<void*>(node, Game::Fade_LinkedRef);
		if (!ref) return false;
		const float* bound = At<const float*>(node, Game::Ni_WorldBound);
		if (!bound || !(bound[3] > 0.0f) || (At<UInt32>(node, Game::Ni_Flags) & 1u)) return false;
		const UInt32 h = Hash(node);
		Record& rec = Find(node, h);
		const float* pos = &At<float>(node, Game::Ni_WorldTranslate);
		const float scale = At<float>(node, Game::Ni_WorldScale);
		const bool same = rec.kind != kNone && rec.ref == ref &&
			(rec.kind == kMoving || (rec.scale == scale && rec.pos[0] == pos[0] && rec.pos[1] == pos[1] && rec.pos[2] == pos[2]));
		if (!same) {
			rec = Record();
			rec.key = node; rec.ref = ref; rec.scale = scale; rec.pos[0] = pos[0]; rec.pos[1] = pos[1]; rec.pos[2] = pos[2];
			rec.kind = Classify(node, ref, tree, rec.actor);
		}
		rec.lastFrame = NowFrame;
		if (rec.kind == kSkip) return false;
		if (rec.kind == kMoving) {
			if (rec.actor && bound[3] >= 10000.0f) return false;
			if (!rec.actor && !(bound[3] >= kMinRadius)) { S.smallObj += 1; return false; }
			if (!(At<float>(node, Game::Fade_Alpha) >= 0.999f)) { S.fading += 1; return false; }
			const float r = bound[3], m = rec.actor ? r * 0.1f + 24.0f : r * 0.05f + 16.0f;
			for (int i = 0; i < 3; i++) { rec.mn[i] = bound[i] - r - m; rec.mx[i] = bound[i] + r + m; }
			S.moving += 1;
			if (DistanceToBox(Now.pos, rec.mn, rec.mx) < kNearDistance) { S.nearCam += 1; rec.streak = 0; return false; }
			if (!TestDueHash(h, rec)) { S.skippedTests += 1; return false; }
			AxisCorners(rec.mn, rec.mx, rec.corner);
			double dummy = 0;
			float dbg[4] = {};
			const bool cov = Covered(rec.corner, DebugOverlay ? dbg : nullptr);
			return Decide(rec, cov, dummy, S.movingHidden, DebugOverlay ? dbg : nullptr);
		}
		if (!(bound[3] >= kMinRadius)) { S.smallObj += 1; return false; }
		if (!tree && !(At<float>(node, Game::Fade_Alpha) >= 0.999f)) { S.fading += 1; return false; }
		const bool boundMoved = rec.geoms && (std::fabs(bound[0] - rec.bound[0]) > 1.0f || std::fabs(bound[1] - rec.bound[1]) > 1.0f ||
			std::fabs(bound[2] - rec.bound[2]) > 1.0f || std::fabs(bound[3] - rec.bound[3]) > (std::max)(1.0f, rec.bound[3] * 0.01f));
		if (!rec.geoms || rec.partial || (boundMoved && !rec.animated)) {
			if (boundMoved) S.rebuiltBound += 1;
			BuildBox(node, bound, rec, tree);
			CornerBox(rec.corner, rec.mn, rec.mx);
			for (int i = 0; i < 4; i++) rec.bound[i] = bound[i];
		}
		if (tree) S.trees += 1; else { S.objects += 1; S.objGeoms += rec.geoms; }
		if (rec.animated) {
			S.animated += 1;
			for (int i = 0; i < 3; i++) { rec.mn[i] = bound[i] - bound[3]; rec.mx[i] = bound[i] + bound[3]; }
			if (DistanceToBox(Now.pos, rec.mn, rec.mx) < kNearDistance) { S.nearCam += 1; rec.streak = 0; return false; }
			if (!TestDueHash(h, rec)) { S.skippedTests += 1; return false; }
			AxisCorners(rec.mn, rec.mx, rec.corner);
		} else {
			if (DistanceToBox(Now.pos, rec.mn, rec.mx) < kNearDistance) { S.nearCam += 1; rec.streak = 0; return false; }
			if (!TestDueHash(h, rec)) { S.skippedTests += 1; return false; }
		}
		bool covered = false;
		float dbg[4] = {};
		if (same && !boundMoved && !rec.animated && rec.workerFrame == NowFrame && !DebugOverlay) {
			covered = rec.workerCovered != 0;
			S.workerHits += 1;
		} else {
			covered = Covered(rec.corner, DebugOverlay ? dbg : nullptr);
		}
		const bool skip = tree ? Decide(rec, covered, S.objTested, S.treesHidden, DebugOverlay ? dbg : nullptr)
			: Decide(rec, covered, S.objTested, S.objHidden, DebugOverlay ? dbg : nullptr);
		if (!tree && rec.streak >= 2) S.objHiddenGeoms += rec.geoms;
		return skip;
	}

	typedef bool(__thiscall* WithinFrustum_t)(void*, void*);
	inline bool CollectMultiBound(void* node, void* culler) {
		if (!node || !culler) return false;
		void* mb = At<void*>(node, Game::MBNode_MultiBound);
		void* shape = mb ? At<void*>(mb, Game::MB_Shape) : nullptr;
		const UInt16 children = At<UInt16>(node, Game::Node_ChildSize);
		if (!shape || !children || *(UInt32*)shape != Game::Vtbl_MBAABB) return false;
		const float* c = &At<float>(shape, Game::MBAABB_Center);
		const float* h = &At<float>(shape, Game::MBAABB_HalfExtents);
		if (!(h[0] > 0.0f && h[1] > 0.0f && h[2] >= 0.0f && h[0] < 1.0e6f && h[1] < 1.0e6f && h[2] < 1.0e6f)) return false;
		void** childBase = At<void**>(node, Game::Node_ChildBase);
		void* child = childBase ? *childBase : nullptr;
		if (!child) return false;
		UInt8 kind = kNone;
		Record* cached = FindExisting(node);
		if (cached && cached->kind != kNone) {
			kind = cached->kind;
		} else {
			if (children == 1 && h[0] == 1024.0f && h[1] == 1024.0f && child && IsKindOf(child, Game::RTTI_NiGeometry)) kind = kLand;
			else {
				void* p = At<void*>(node, Game::Ni_Parent);
				for (int i = 0; p && i < 4 && !kind; ++i, p = At<void*>(p, Game::Ni_Parent)) if (NameIs(p, "LandLOD")) kind = kLod;
			}
			if (!kind) return false;
		}
		if (!(*(WithinFrustum_t**)shape)[Game::VSlot_MBShapeWithinFrustum](shape, (char*)culler + Game::Culler_Planes)) return false;
		const UInt32 kh = Hash(node);
		Record& rec = Find(node, kh);
		const bool unchanged = rec.lastFrame != 0 && rec.kind == kind && rec.pos[0] == c[0] && rec.pos[1] == c[1] && rec.pos[2] == c[2] &&
			rec.half[0] == h[0] && rec.half[1] == h[1] && rec.half[2] == h[2];
		if (!unchanged) {
			rec = Record();
			rec.key = node; rec.kind = kind; rec.geoms = 1;
			for (int i = 0; i < 3; ++i) { rec.pos[i] = c[i]; rec.half[i] = h[i]; }
			float mn[3], mx[3];
			for (int i = 0; i < 3; ++i) {
				const float m = kind == kGrass ? 32.0f : (i == 2 ? 32.0f : 0.0f);
				mn[i] = c[i] - h[i] - m; mx[i] = c[i] + h[i] + m;
			}
			AxisCorners(mn, mx, rec.corner);
			for (int i = 0; i < 3; ++i) { rec.mn[i] = mn[i]; rec.mx[i] = mx[i]; }
		}
		rec.lastFrame = NowFrame;
		double& seen = kind == kLand ? S.land : kind == kGrass ? S.grass : S.lod;
		double& hidden = kind == kLand ? S.landHidden : kind == kGrass ? S.grassHidden : S.lodHidden;
		seen += 1;
		if (DistanceToBox(Now.pos, rec.mn, rec.mx) < kNearDistance) { S.nearCam += 1; rec.streak = 0; return false; }
		if (!TestDueHash(kh, rec)) { S.skippedTests += 1; return false; }
		bool covered = false;
		float dbg[4] = {};
		if (unchanged && rec.workerFrame == NowFrame && !DebugOverlay) {
			covered = rec.workerCovered != 0;
			S.workerHits += 1;
		} else {
			covered = Covered(rec.corner, DebugOverlay ? dbg : nullptr);
		}
		double dummy = 0;
		return Decide(rec, covered, dummy, hidden, DebugOverlay ? dbg : nullptr);
	}

	inline bool SafeCollectFade(void* node, bool tree) {
		__try { return CollectFade(node, tree); }
		__except (EXCEPTION_EXECUTE_HANDLER) { OnFault("the objects' test"); return false; }
	}
	inline bool SafeCollectMultiBound(void* node, void* culler) {
		__try { return CollectMultiBound(node, culler); }
		__except (EXCEPTION_EXECUTE_HANDLER) { OnFault("the land / grass test"); return false; }
	}
	inline void SafeBeginMain(NiCamera* camera) {
		__try { BeginMain(camera); }
		__except (EXCEPTION_EXECUTE_HANDLER) { OnFault("the grid's read back"); Valid = false; Mode = 0; }
	}

	inline void CheckFalseCulls() {
		const UInt32 slot = SrcFrame & 3;
		if (HiddenFrame[slot] != SrcFrame || HiddenBoxes[slot].empty()) return;
		const bool valid = Valid, inGrid = InGridView, aim = SameAim;
		LevelSizes(SrcW, SrcH);
		float* dst = Level[0].data();
		for (UINT k = 0; k < SrcW * SrcH; k++) dst[k] = SrcAll[k];
		BuildMips();
		const View saved = TestView;
		SetProjection(SrcView);
		Valid = true; InGridView = true; SameAim = true; Checking = true;
		const std::vector<float>& v = HiddenBoxes[slot];
		S.checkFrames += 1;
		for (size_t i = 0; i + 25 <= v.size(); i += 25) {
			S.checked += 1;
			const float (*c)[3] = (const float (*)[3])&v[i];
			float dbgBounds[4] = {};
			if (Covered(c, DebugOverlay ? dbgBounds : nullptr)) continue;
			S.falseCulls += 1;
			if (DebugOverlay) PushDebugBox(dbgBounds[0], dbgBounds[1], dbgBounds[2], dbgBounds[3], 1);
			if (FalseLogs < 12 && SrcFrame > 600) {
				FalseLogs++;
				float mn[3], mx[3], zmin = 1e30f, umin = 1e9f, umax = -1e9f, wmin = 1e9f, wmax = -1e9f;
				CornerBox(c, mn, mx);
				for (int k = 0; k < 8; k++) {
					const float d0 = c[k][0] - SrcView.pos[0], d1 = c[k][1] - SrcView.pos[1], d2 = c[k][2] - SrcView.pos[2];
					const float z = d0 * SrcView.fwd[0] + d1 * SrcView.fwd[1] + d2 * SrcView.fwd[2];
					const float iz = 1.0f / (std::max)(z, 1.0f);
					const float u = (d0 * SrcView.side[0] + d1 * SrcView.side[1] + d2 * SrcView.side[2]) * iz * Su + Ou;
					const float w = (d0 * SrcView.up[0] + d1 * SrcView.up[1] + d2 * SrcView.up[2]) * iz * Sw + Ow;
					zmin = (std::min)(zmin, z); umin = (std::min)(umin, u); umax = (std::max)(umax, u); wmin = (std::min)(wmin, w); wmax = (std::max)(wmax, w);
				}
				float worst = 0.0f;
				for (int y = (std::max)((int)wmin, 0); y <= (std::min)((int)wmax, (int)SrcH - 1); y++)
					for (int x = (std::max)((int)umin, 0); x <= (std::min)((int)umax, (int)SrcW - 1); x++) worst = (std::max)(worst, SrcAll[y * SrcW + x]);
				Logger::Log("UNOFFICIAL Occlusion false cull (frame %u): kind %d, box %.0f x %.0f x %.0f at (%.0f, %.0f, %.0f), nearest z %.0f, cells %.1f-%.1f x %.1f-%.1f, farthest occluder there %.0f",
					SrcFrame, (int)v[i + 24], mx[0] - mn[0], mx[1] - mn[1], mx[2] - mn[2], (mn[0] + mx[0]) * 0.5f, (mn[1] + mx[1]) * 0.5f, (mn[2] + mx[2]) * 0.5f,
					zmin, umin, umax, wmin, wmax, worst);
			}
		}
		Valid = valid; InGridView = inGrid; SameAim = aim;
		if (saved.valid) SetProjection(saved);
		else TestView = saved;
		Checking = false;
		HiddenBoxes[slot].clear();
	}

	// ---- hooks ----
	typedef void(__cdecl* Accumulate_t)(void*, void*, void*);
	typedef void(__thiscall* OnVisible_t)(void*, void*);
	inline Accumulate_t OrigAccumulate = nullptr;
	inline OnVisible_t OrigFade = nullptr, OrigTree = nullptr, OrigMultiBound = nullptr;
	inline bool InMain = false;
	inline void* MainCuller = nullptr;
	inline int FadeDepth = 0;

	inline bool Active(void* culler) { return InMain && culler == MainCuller && !Faulted && (DWORD)__readfsdword(0x24) == MainThread; }
	inline bool Ring0BypassNow = false;

	struct TestTimer {
		bool on; LARGE_INTEGER t0;
		TestTimer() : on(GpuTimer::Enabled) { if (on) QueryPerformanceCounter(&t0); }
		~TestTimer() { if (on) S.testMs += MsSince(t0); }
	};
	inline bool TimedFade(void* node, bool tree) { TestTimer t; return SafeCollectFade(node, tree); }
	inline bool TimedMultiBound(void* node, void* culler) { TestTimer t; return SafeCollectMultiBound(node, culler); }

	inline void __cdecl AccumulateHook(void* camera, void* scene, void* culler) {
		const bool main = GetCurrentThreadId() == MainThread && camera && !Faulted && !(GridFailed && ComputeFailed);
		if (main) {
			SafeBeginMain((NiCamera*)camera);
			if (Now.valid && Mode != 0) {
				View v = {};
				ReadCamera((NiCamera*)camera, v);
				const float dx = v.pos[0] - Now.pos[0], dy = v.pos[1] - Now.pos[1], dz = v.pos[2] - Now.pos[2];
				const float dot = v.fwd[0] * Now.fwd[0] + v.fwd[1] * Now.fwd[1] + v.fwd[2] * Now.fwd[2];
				if (dx * dx + dy * dy + dz * dz > 0.25f || dot < 0.99999f || v.l != Now.l || v.t != Now.t) {
					S.camMismatch += 1;
					if (CamLogs < 5) {
						CamLogs++;
						Logger::Log("UNOFFICIAL Occlusion: the main view's camera differs from the shadow maps' (frame %u): moved %.3f, forward dot %.7f, frustum l %.5f / %.5f, t %.5f / %.5f, near %.3f / %.3f",
							NowFrame, std::sqrt(dx * dx + dy * dy + dz * dz), dot, v.l, Now.l, v.t, Now.t, v.n, Now.n);
					}
					__try { BeginMain((NiCamera*)camera, true); }
					__except (EXCEPTION_EXECUTE_HANDLER) { OnFault("the grid's read back"); Valid = false; Mode = 0; }
				}
			}
			WaitBatchDone();
			InMain = Mode != 0;
			MainCuller = culler;
			FadeDepth = 0;
			VertexBudget = kVertexBudget;
		}
		float savedLodAdj = 0.0f;
		bool lockLod0 = false;
		if (main) {
			static UInt32 sLodLockHold = 0u;
			const bool isExterior = Player && Player->GetWorldSpace() != nullptr;
			const bool outerNow = GpuDrivenWorld::IsOuterActive();
			if (!isExterior) sLodLockHold = 0u;
			else if (outerNow) sLodLockHold = 90u;
			else if (sLodLockHold > 0u) sLodLockHold--;
			lockLod0 = isExterior && (outerNow || sLodLockHold > 0u);
		}
		if (lockLod0) {
			NiCamera* cam = (NiCamera*)camera;
			savedLodAdj = cam->LODAdjust;
			cam->LODAdjust = 0.05f;
			static bool sLoggedLodLock = false;
			if (!sLoggedLodLock) {
				sLoggedLodLock = true;
				Logger::Log("UNOFFICIAL OuterRingLod: NiLODNode locked to LOD0 inside 5x5 (NiCamera::LODAdjust 0.05) so mid-range canyon rocks match outer-ring geometry without popping");
			}
		}
		const bool ring0Bypass = (GetCurrentThreadId() == MainThread && camera && culler) &&
			GpuDrivenWorld::BeginRing0Accumulate((NiCamera*)camera);
		Ring0BypassNow = ring0Bypass;
		if (ring0Bypass) {
			MainCuller = culler;
			FadeDepth = 0;
		}
		OrigAccumulate(camera, scene, culler);
		Ring0BypassNow = false;
		if (lockLod0) ((NiCamera*)camera)->LODAdjust = savedLodAdj;
		InMain = false;
	}
	__declspec(noinline) inline UInt32 SafeReadFadeRefFid(void* node) {
		__try {
			if (!node) return 0u;
			const void* r = At<const void*>(node, Game::Fade_LinkedRef);
			if (r && (uintptr_t)r > 0x10000u) return *(const UInt32*)((const UInt8*)r + Game::Form_ID);
		} __except (EXCEPTION_EXECUTE_HANDLER) {}
		return 0u;
	}
	__declspec(noinline) inline void SafeSnapFadeAlphaIfOuterSlow(void* node) {
		const UInt32 fid = SafeReadFadeRefFid(node);
		if (fid == 0u || !GpuDrivenWorld::IsOuterRefCovered(fid)) return;
		__try {
			const UInt32 mult = At<UInt32>(node, Game::Fade_MultType);
			if (mult == Game::kLodActors || mult == Game::kLodBodyPart || mult == Game::kLodMenu || mult == Game::kLodInvisible)
				return;
			const void* r = At<const void*>(node, Game::Fade_LinkedRef);
			if (r && (uintptr_t)r > 0x10000u) {
				const UInt8 refType = *(const UInt8*)((const UInt8*)r + Game::Form_Type);
				if (refType == Game::kCharacter || refType == Game::kCreature ||
					(refType >= Game::kMissile && refType <= Game::kFlame) || refType == Game::kContBeam)
					return;
				const void* base = *(const void* const*)((const UInt8*)r + Game::Ref_Base);
				if (base && (uintptr_t)base > 0x10000u) {
					const UInt8 baseType = *(const UInt8*)((const UInt8*)base + Game::Form_Type);
					if (baseType == Game::kLIGH || baseType == Game::kPWAT) return;
				}
			}
			if (At<float>(node, Game::Fade_Alpha) < 1.0f) {
				At<float>(node, Game::Fade_Alpha) = 1.0f;
			}
		} __except (EXCEPTION_EXECUTE_HANDLER) {}
	}
	inline void SafeSnapFadeAlphaIfOuter(void* node) {
		if (!node || At<float>(node, Game::Fade_Alpha) >= 1.0f) return;
		SafeSnapFadeAlphaIfOuterSlow(node);
	}
	inline void __fastcall FadeOnVisibleHook(void* node, void*, void* culler) {
		if (FadeDepth == 0 && node && At<float>(node, Game::Fade_Alpha) < 1.0f && GpuDrivenWorld::IsOuterActive())
			SafeSnapFadeAlphaIfOuterSlow(node);
		if (Ring0BypassNow && FadeDepth == 0 && node && culler == MainCuller && (DWORD)__readfsdword(0x24) == MainThread &&
			At<float>(node, Game::Fade_Alpha) >= 0.999f && GpuDrivenWorld::ShouldBypassAccumulateFadeNode(node)) {
			return;
		}
		if (Active(culler)) {
			if (FadeDepth == 0 && TimedFade(node, false)) return;
			++FadeDepth; OrigFade(node, culler); --FadeDepth;
			return;
		}
		if (Ring0BypassNow && culler == MainCuller && (DWORD)__readfsdword(0x24) == MainThread) {
			++FadeDepth; OrigFade(node, culler); --FadeDepth;
			return;
		}
		OrigFade(node, culler);
	}
	inline void __fastcall TreeOnVisibleHook(void* node, void*, void* culler) {
		if (FadeDepth == 0 && node && At<float>(node, Game::Fade_Alpha) < 1.0f && GpuDrivenWorld::IsOuterActive())
			SafeSnapFadeAlphaIfOuterSlow(node);
		if (Ring0BypassNow && FadeDepth == 0 && node && culler == MainCuller && (DWORD)__readfsdword(0x24) == MainThread &&
			At<float>(node, Game::Fade_Alpha) >= 0.999f && GpuDrivenWorld::ShouldBypassAccumulateFadeNode(node)) {
			return;
		}
		if (Active(culler)) {
			if (FadeDepth == 0 && TimedFade(node, true)) return;
			if (FadeDepth == 0 && GpuDrivenWorld::IsOuterActive()) {
				const UInt32 fid = SafeReadFadeRefFid(node);
				if (fid != 0u && GpuDrivenWorld::IsOuterRefCovered(fid))
					GpuDrivenWorld::NotifyNearRefDrawn(fid);
			}
			++FadeDepth; OrigTree(node, culler); --FadeDepth;
			return;
		}
		if (FadeDepth == 0 && GpuDrivenWorld::IsOuterActive()) {
			const UInt32 fid = SafeReadFadeRefFid(node);
			if (fid != 0u && GpuDrivenWorld::IsOuterRefCovered(fid))
				GpuDrivenWorld::NotifyNearRefDrawn(fid);
		}
		if (Ring0BypassNow && culler == MainCuller && (DWORD)__readfsdword(0x24) == MainThread) {
			++FadeDepth; OrigTree(node, culler); --FadeDepth;
			return;
		}
		OrigTree(node, culler);
	}
	inline void __fastcall MultiBoundOnVisibleHook(void* node, void*, void* culler) {
		if (Active(culler) && FadeDepth == 0 && TimedMultiBound(node, culler)) return;
		OrigMultiBound(node, culler);
	}

	inline UInt32 ReplaceVirtual(UInt32 slot, void* fn) {
		const UInt32 previous = *(UInt32*)slot;
		SafeWrite32(slot, (UInt32)fn);
		return previous;
	}

	inline void Install() {
		if (Installed) return;
		MainThread = GetCurrentThreadId();
		if (GetModuleHandleA("FNV-Occlusion-Culling.dll") || GetModuleHandleA("OcclusionCulling.dll")) {
			ExternalConflict = true;
			Logger::Log("[WARNING] UNOFFICIAL Occlusion: external occlusion culling plugin detected; native Occlusion disabled to prevent double hooking");
			return;
		}
		const UInt32 site = Game::Call_MainAccumulate;
		if (*(UInt8*)site != 0xE8) { Logger::Log("UNOFFICIAL Occlusion: %08X is not a call (another plugin?): not hooked, occlusion culling off", site); GridFailed = true; return; }
		const UInt32 target = site + 5 + *(SInt32*)(site + 1);
		OrigAccumulate = (Accumulate_t)target;
		WriteRelCall(site, (UInt32)&AccumulateHook);
		OrigFade = (OnVisible_t)ReplaceVirtual(Game::Vtbl_FadeOnVisible, (void*)&FadeOnVisibleHook);
		OrigTree = (OnVisible_t)ReplaceVirtual(Game::Vtbl_TreeOnVisible, (void*)&TreeOnVisibleHook);
		OrigMultiBound = (OnVisible_t)ReplaceVirtual(Game::Vtbl_MultiBoundOnVisible, (void*)&MultiBoundOnVisibleHook);
		Installed = true;
		Logger::Log("UNOFFICIAL Occlusion: hooked the main gathering %08X -> %08X%s, BSFadeNode::OnVisible -> %08X%s, BSTreeNode::OnVisible -> %08X%s, BSMultiBoundNode::OnVisible -> %08X%s",
			site, target, target == Game::Fn_AccumulateScene ? "" : " (another plugin's)",
			(UInt32)OrigFade, (UInt32)OrigFade == Game::Fn_FadeOnVisible ? "" : " (another plugin's)",
			(UInt32)OrigTree, (UInt32)OrigTree == Game::Fn_TreeOnVisible ? "" : " (another plugin's)",
			(UInt32)OrigMultiBound, (UInt32)OrigMultiBound == Game::Fn_MultiBoundOnVisible ? "" : " (another plugin's)");
	}

	inline void OnFrameEnd() {
		const UInt32 f = DeferredDepth::FrameNumber();
		if (f % 300 == 0 && !LampTable.empty()) {
			for (auto it = LampTable.begin(); it != LampTable.end();) {
				if (f - it->second.lastFrame > 300u) it = LampTable.erase(it);
				else ++it;
			}
		}
		if (S.frames < 300) return;
		if (GpuTimer::Enabled) {
			const double n = S.frames;
			Logger::Log("OCCLUSION %.0f frames (mode %d%s): grid %ux%u read back, usable %.0f%% of frames (camera still %.0f%%), %.1f frames old; copies late %.2f a frame | CPU a frame: lock + copy %.3f ms (worst %.2f, %.0f over 0.5 ms), "
				"reproject %.3f ms (worker wait %.3f ms, %.0f jobs, %.0f hits), copy call %.3f ms, the tests %.3f ms (%.0f box tests, %.0f visible ones not due)",
				n, Mode, UseWorker && Worker::Thread ? ", worker" : "", SrcW, SrcH, 100.0 * S.validFrames / n, 100.0 * S.stillFrames / n, S.validFrames ? S.age / S.validFrames : 0.0, S.late / n, S.lockMs / n, S.lockMax, S.lockSlow,
				S.validFrames ? S.reprojectMs / S.validFrames : 0.0, S.workerWaitMs / n, S.workerJobs, S.workerHits / n, S.gridFrames ? S.copyMs / S.gridFrames : 0.0, S.testMs / n, S.tests / n, S.skippedTests / n);
			Logger::Log("OCCLUSION per frame: objects %.1f tested, %.1f covered (%.0f of %.0f shapes) | trees %.1f, %.1f covered | NPCs and doors %.1f, %.1f covered | "
				"land quadrants %.1f, %.1f covered | grass groups %.1f, %.1f covered | terrain LOD %.1f, %.1f covered | lamps %.1f tested, %.1f covered (cubes skipped %.1f) | not tested: near %.1f, small %.1f, fading in %.1f, off view %.1f | boxes built %.1f",
				S.objTested / n, S.objHidden / n, S.objHiddenGeoms / n, S.objGeoms / n, S.trees / n, S.treesHidden / n, S.moving / n, S.movingHidden / n,
				S.land / n, S.landHidden / n, S.grass / n, S.grassHidden / n, S.lod / n, S.lodHidden / n, S.lampsTested / n, S.lampsHidden / n, S.lampCubesSkipped / n,
				S.nearCam / n, S.smallObj / n, S.fading / n, S.offView / n, S.boxesBuilt / n);
			Logger::Log("OCCLUSION checks: false culls %.0f of %.0f hidden boxes re-tested against their own frame's grid (%.0f frames) | camera differed from the shadow maps' %.0f frames | "
				"grid from another place dropped %.0f | still frames with two grids %.0f | boxes rebuilt for a moved bound %.1f a frame, moving-part objects %.1f a frame",
				S.falseCulls, S.checked, S.checkFrames, S.camMismatch, S.placeChanged, S.stableFrames, S.rebuiltBound / n, S.animated / n);
			Logger::Log("OCCLUSION sun shadow casters per frame (fresh cascades): %.1f met, %.1f hidden in the main view and tested, %.1f left out (their shadow falls only on hidden ground); kept: %.1f in view themselves, %.1f near, the rest by their shadow's sweep; %.3f ms",
				S.sunCasters / n, S.sunTight / n, S.sunHidden / n, S.sunSelfSeen / n, S.sunNear / n, S.sunMs / n);
		}
		S = Stats();
	}
}
