#include "GpuGrass.h"
#include <cmath>
#include <vector>
#include "../../core/DxvkCompute.h"
#include "../../core/GpuProfiler.h"
#include "../../core/NewGrass.h"	// the card's model (height, width, sway) and colour ramp / silhouette, read once per grass model
#include "../../core/GrassWind.h"	// [Shaders.Grass.Wind]: the field wind's lanes and clock (the card shaders get the same)
#include "../../core/GrassShadows.h"	// UNOFFICIAL 2026-11-04 Enabled ([Shaders.Grass.Main] CastShadows) for the flashlight casters
#include "../../core/CapturedNormals.h"	// UNOFFICIAL 2026-11-12 grass records (EndEarly: BeforeForeignDraw)
#include "../../core/ForwardCloudShadows.h"	// UNOFFICIAL 2026-11-17 fast-restart: the volumetric clouds' shadow on the strands (ForwardShadows on)
#include "../../core/Occlusion.h"

// UNOFFICIAL 2026-10-27 GPU grass: see GpuGrass.h. Shaders: src\hlsl\NewVegas\Compute\GpuGrass* (.glsl, Cull.comp, .vert, .frag).

namespace GpuGrass {

namespace {
	struct SettingsStruct {
		bool	Enabled = false;
		bool	KeepCards = false;			// true = the game's card stays and the strands are added round it (NewGrass's hybrid)
		float	BladeDistance = 7000.0f;	// pieces whose nearest tuft is farther stay the game's cards (a whole piece at a time)
		float	Density = 1.0f;				// clumps per game tuft (1 = the game's own tufts; more = extra clumps of the same plant beside each)
		float	ExtraRadius = 60.0f;		// how far from its tuft an extra clump may stand (units)
		int		Blades = 64;				// strands per clump up to LodNear
		int		BladesFar = 8;				// strands per clump from LodFar on
		float	LodNear = 600.0f, LodFar = 2500.0f;
		float	DetailDistance = 1200.0f;	// strands nearer than this have 5 triangles (a curve), farther ones 1
		float	Coverage = 1.0f;			// the strands of a clump together cover this many times the card's opaque area
		float	MinPixelWidth = 0.75f;		// no strand narrower than this many pixels (far strands widen instead of shimmering)
		float	HeightScale = 0.9f, LengthMin = 0.4f, TipReach = 1.0f, Spread = 0.15f, Bend = 0.5f, Kink = 0.5f, Droop = 0.5f, Flutter = 0.15f;
		float	Variation = 0.2f, TipLift = 0.3f, Saturation = 1.0f;
		int		MaxBlades = 524288;			// strands per list (near / far) a frame can hold
		int		DebugView = 0;				// 1 near strands red, far blue; 2 a colour per game grass draw
		int		Log = 0;					// 1 = the GPU's counts every 300 frames (readback, never waits)
	};
	SettingsStruct S;

	struct DrawRec {				// GpuGrass.glsl GGDraw (std430, 128 bytes)
		float shape[4], scaleMask[4], sun[4], ambient[4], ramp[4][4];
	};
	static_assert(sizeof(DrawRec) == 128, "GGDraw layout");

	struct FrameBlock {				// GpuGrass.glsl GG_FRAME_BLOCK (std140, 768 bytes)
		float rows[4][4];
		float cam[4], sunDir[4], wind[4], fade[4], fogParam[4], fogColor[4], lod[4], shape[4], shape2[4], shape3[4], lanes[4], misc[4], look[4];
		float planes[4][4];
		float bend[4];				// UNOFFICIAL 2026-11-04 the player's bend (GrassShaders::Constants.Bend, BendPush)
		float lampData[4], lampPos[8][4], lampColor[8][4];	// UNOFFICIAL 2026-11-04 the grass lamps (GrassShaders::UpdateLights)
		float spot[3][4];			// UNOFFICIAL 2026-11-04 the deferred flashlight (GrassShaders::Spot)
		float spotShadowRows[4][4], spotShadowShift[4], spotShadowParams[4];	// and its shadow map (GpuGrass.frag)
		float cloud[4], cloudLight[4];	// UNOFFICIAL 2026-11-17 the volumetric clouds' shadow with ForwardShadows on (GpuGrassCull.comp)
	};
	static_assert(sizeof(FrameBlock) == 800, "GG_FRAME_BLOCK layout");

	const unsigned kMaxDraws = 1024;		// grass draws a frame (the draw index has 12 bits; d30 noon has ~210 early draws)
	const unsigned kMaxTufts = 524288;		// tufts a frame (d30 noon ~48k)
	const unsigned kStatsBytes = 80;		// the indirect arguments (2 x 16), the cull pass's counters (32) and (2026-11-16) the count pass's sums (16)
	// Buffer slots: ONE number per buffer, never shared between a uniform and a storage buffer (they meet in the same DXVK slot).
	enum : UINT { SlotFrame = 0, SlotTufts = 1, SlotTuftDraw = 2, SlotDraws = 3, SlotBlades = 4, SlotArgs = 5, SlotSpotShadow = 6, SlotCloud = 7, SlotHiz = 8 };	// (6: 2026-11-04, the fragment's image; 7: 2026-11-17, the cull pass's cloud map; 8: 2026-12-02 Hi-Z)

	// UNOFFICIAL 2026-11-17 the cull pass's cloud map (GpuGrassCull.comp t_cloud): the volumetric clouds' shadow map while it is made; otherwise
	// the depth buffer stands in (bound, never read: the frame block's strength is 0 then), as the strands' flashlight map does
	IDirect3DBaseTexture9* CloudMap() {
		VolumetricCloudsEffect* clouds = TheShaderManager->Effects.VolumetricClouds;
		if (clouds && clouds->rtMapValid && clouds->Textures.ShadowTexture) return clouds->Textures.ShadowTexture;
		std::string depthName = "TESR_DepthBuffer";
		IDirect3DBaseTexture9** slot = TheTextureManager->GetTextureSlotByName(depthName);
		return slot ? *slot : nullptr;
	}

	ID3D9NvrExtGeometry*		Geometry = nullptr;
	ID3D9NvrExtGeometryScene*	Scene = nullptr;
	ID3D9NvrExtReadback*		Readback = nullptr;
	ID3D9NvrExtPipeline*		CullPipeline = nullptr;
	ID3D9NvrExtPipeline*		CountPipeline = nullptr;	// UNOFFICIAL 2026-11-16 grass-cull: GpuGrassCount.spv, what each list is asked for (nullptr: no budget, as before)
	ID3D9NvrExtPipeline*		NearPipeline = nullptr;
	ID3D9NvrExtPipeline*		FarPipeline = nullptr;
	ID3D9NvrExtPipeline*		NearCasterPipeline = nullptr;	// UNOFFICIAL 2026-11-04 the strands into the flashlight's shadow map (nullptr: none)
	ID3D9NvrExtPipeline*		FarCasterPipeline = nullptr;
	ID3D9NvrExtPipeline*		NearRecordsPipeline = nullptr;	// UNOFFICIAL 2026-11-17 the strands' records for SunFar (GpuGrassRecords.frag; nullptr: none)
	ID3D9NvrExtPipeline*		FarRecordsPipeline = nullptr;
	unsigned					RecordFrames = 0;
	FrameBlock					LastBlock = {};		// the last strand frame's block and eye (DrawFlashlightCasters)
	double						LastEye[3] = {};
	UInt32						LastBlockFrame = 0;
	ID3D9NvrExtBuffer*			FrameBuf = nullptr;
	ID3D9NvrExtBuffer*			DrawBuf = nullptr;
	ID3D9NvrExtBuffer*			TuftBuf = nullptr;
	ID3D9NvrExtBuffer*			TuftDrawBuf = nullptr;
	ID3D9NvrExtBuffer*			BladeBuf = nullptr;
	ID3D9NvrExtBuffer*			ArgsBuf = nullptr;
	ID3D9NvrExtBuffer*			ReadbackBuf = nullptr;
	UINT						TuftCapacity = 0, BladeCapacity = 0;
	// UNOFFICIAL 2026-11-16 grass-cull: the strand lists grow past MaxBlades when the grass needs it (never shrink in a session): to every
	// clump uploaded this frame (so each can keep a strand: nothing is dropped) and to the most strands a list was asked for (read back a
	// few frames late; until then the budget thins the clumps). At most kMaxBladesCap per list.
	UINT						BladeFloor = 0;
	bool						BladeGrowFailed = false;	// a growth was refused (memory): no more tries this session
	const UINT					kMaxBladesCap = 2097152;
	bool						Tried = false, Off = false;

	// One early grass call.
	bool		Active = false, Hooked = false, Armed = false, Replaced = false;
	void*		ArmPass = nullptr;
	int			ArmPart = 0;
	float		ArmNearest = 0.0f;
	NewGrass::DrawIndexedPrimitiveFn Next = nullptr;
	std::vector<D3DXVECTOR4>	Tufts;
	std::vector<UInt32>			TuftDraw;
	std::vector<DrawRec>		Draws;
	bool		HaveGlobals = false;
	float		Globals[16][4];			// c0-c15 of the first caught draw (sun direction, wind, fade, ModelViewProj, fog)
	// The depth compare the game's grass draws use, from the DEVICE (2026-10-27 bulk run 2: nothing visible was drawn; the compare came
	// from the game's own render-state cache, and the reversed depth buffer is set on the device past that cache, so a cached LESSEQUAL
	// against a depth buffer cleared to 0 rejected every strand: tests/gpugrass_draw_check.cpp draws 0 pixels with LESS_OR_EQUAL and
	// 227k with GREATER_OR_EQUAL). The cache's value is kept for the log.
	DWORD		ZFuncDevice = D3DCMP_GREATEREQUAL, ZFuncCache = 0;

	unsigned	StatCaught = 0, StatLetThrough = 0, StatFar = 0, StatNotCard = 0, StatNormals = 0, StatMoved = 0, StatFull = 0, StatSwallowed = 0;
	UInt32		Frames = 0;
	// UNOFFICIAL 2026-11-16 grass-cull (docs/next/GRASS-CULL.md), Log 2 (test only): a line every frame with the CPU side of the strand pass
	// (what was caught, what the cull pass is handed, whether the strands were drawn and what stopped them) and the GPU's counts read back
	// every frame, for a camera pan.
	const char*	StrandFail = nullptr;		// why this frame's RenderStrands drew nothing (nullptr: drawn)
	bool		CardsLost = false;			// this frame's caught cards were skipped and no strands were drawn for them (StrandsFailed)
	unsigned	DiagLines = 0;
	bool		ReadbackPending = false;
	UInt32		ReadbackFrame = 0;
	UInt32		ReadbackTufts = 0;		// tufts uploaded in the frame whose counts are being read back
	UInt32		ReadbackCount = 0, BadCounts = 0;
	unsigned	ReadbackWarned = 0;

	void TurnOff(const char* why) {
		Off = true;
		Logger::Log("UNOFFICIAL GPU grass: off for this session: %s (the game's grass as before)", why);
	}

	bool MakeBuffer(UINT size, UINT flags, const char* name, ID3D9NvrExtBuffer*& out) {
		DxvkCompute::Drop(out);
		NVR_EXT_BUFFER_DESC desc = { size, flags, name };
		if (FAILED(DxvkCompute::Extension()->CreateBuffer(&desc, &out)) || !out) { out = nullptr; return false; }
		return true;
	}

	// UpdateBuffer takes at most 64 KiB a call.
	bool Upload(ID3D9NvrExtBuffer* buffer, const void* data, UINT size) {
		ID3D9NvrExt* ext = DxvkCompute::Extension();
		const unsigned char* p = (const unsigned char*)data;
		for (UINT done = 0; done < size;) {
			const UINT n = (std::min)(size - done, 65536u);
			if (FAILED(ext->UpdateBuffer(buffer, done, n, p + done))) return false;
			done += n;
		}
		return true;
	}

	bool EnsureBladeCapacity();	// (below: the strand lists, MaxBlades or what the grass asks for)

	bool Ready() {
		if (Off) return false;
		ID3D9NvrExt* ext = DxvkCompute::Extension();
		if (!Tried) {
			Tried = true;
			if (!ext || FAILED(ext->QueryInterface(__uuidof(ID3D9NvrExtGeometry), (void**)&Geometry)) || !Geometry) {
				Geometry = nullptr;
				TurnOff("this d3d9.dll has no geometry passes (needs the Vegas Shaders DXVK fork 1.7-grass)");
				return false;
			}
			if (FAILED(ext->QueryInterface(__uuidof(ID3D9NvrExtGeometryScene), (void**)&Scene)) || !Scene) {
				Scene = nullptr;
				TurnOff("this d3d9.dll cannot draw geometry into the scene with its depth buffer (needs the Vegas Shaders DXVK fork 1.7-grass, fork patch 0024)");
				return false;
			}
			if (FAILED(ext->QueryInterface(__uuidof(ID3D9NvrExtReadback), (void**)&Readback))) Readback = nullptr;	// only for the counts in the log

			// the cull pass: frame block, tufts, their draw, the draws, the strands (written), the counts (written).
			// 2026-10-27 bulk run FIX: every buffer has its OWN slot number. The extension binds a uniform buffer and a read-only
			// storage buffer of the same slot to the same DXVK resource (NvrExtBufferSlotBase + slot): with the frame block and the
			// tufts both on slot 0 the shader read the tufts as its frame block (tuft count = the 5th tuft's size step, ~1), placed
			// nothing, and the cards were skipped all the same: bare ground. (Hi-Z hit the same clash on 10-26.)
			const NVR_EXT_BINDING_DESC cullBindings[] = {
				{ 0, 0, NVR_EXT_BIND_UNIFORM_BUFFER, SlotFrame,    NVR_EXT_VIEW_2D, FALSE, 0 },
				{ 0, 1, NVR_EXT_BIND_STORAGE_BUFFER, SlotTufts,    NVR_EXT_VIEW_2D, FALSE, 0 },
				{ 0, 2, NVR_EXT_BIND_STORAGE_BUFFER, SlotTuftDraw, NVR_EXT_VIEW_2D, FALSE, 0 },
				{ 0, 3, NVR_EXT_BIND_STORAGE_BUFFER, SlotDraws,    NVR_EXT_VIEW_2D, FALSE, 0 },
				{ 0, 4, NVR_EXT_BIND_STORAGE_BUFFER, SlotBlades,   NVR_EXT_VIEW_2D, TRUE,  0 },
				{ 0, 5, NVR_EXT_BIND_STORAGE_BUFFER, SlotArgs,     NVR_EXT_VIEW_2D, TRUE,  0 },
				{ 0, 7, NVR_EXT_BIND_SAMPLED_IMAGE,  SlotCloud,    NVR_EXT_VIEW_2D, FALSE, 0 },	// (2026-11-17 the clouds' shadow map)
				{ 0, 8, NVR_EXT_BIND_STORAGE_BUFFER, SlotHiz,      NVR_EXT_VIEW_2D, FALSE, 0 },	// (2026-12-02 Hi-Z occlusion)
			};
			std::vector<char> words;
			if (!DxvkCompute::LoadSpirv("GpuGrassCull", words)) { TurnOff("Compute\\GpuGrassCull.spv missing"); return false; }
			NVR_EXT_COMPUTE_PIPELINE_DESC cull = {};
			cull.pSpirv = words.data();
			cull.SpirvSize = (UINT)words.size();
			cull.BindingCount = _countof(cullBindings);
			cull.pBindings = cullBindings;
			cull.PushConstantSize = 176;
			cull.pDebugName = "GpuGrassCull";
			if (FAILED(ext->CreateComputePipeline(&cull, &CullPipeline)) || !CullPipeline) { TurnOff("the cull pipeline was refused (DXVK's log says why)"); return false; }
			// UNOFFICIAL 2026-11-16 grass-cull (docs/next/GRASS-CULL.md): the count pass (GpuGrassCull.comp with GG_COUNT 1), the same bindings.
			// Without it a list that overflows drops the clumps that come last (their cards already skipped): grass types gone with the view.
			std::vector<char> countWords;
			if (DxvkCompute::LoadSpirv("GpuGrassCount", countWords)) {
				NVR_EXT_COMPUTE_PIPELINE_DESC count = cull;
				count.pSpirv = countWords.data();
				count.SpirvSize = (UINT)countWords.size();
				count.pDebugName = "GpuGrassCount";
				if (FAILED(ext->CreateComputePipeline(&count, &CountPipeline))) CountPipeline = nullptr;
			}
			Logger::Log("UNOFFICIAL GPU grass: strand budget %s", CountPipeline ? "ready (a full strand list thins its clumps instead of dropping them)" :
				"NOT made (Compute\\GpuGrassCount.spv missing or refused): a full strand list drops the clumps that come last, as before");

			// the strands: the vertex shader reads the frame block, the draws and the strands; the fragment shader writes the colour it got
			std::vector<char> fs, nearVs, farVs;
			if (!DxvkCompute::LoadSpirv("GpuGrass", fs) || !DxvkCompute::LoadSpirv("GpuGrassNearVS", nearVs) || !DxvkCompute::LoadSpirv("GpuGrassFarVS", farVs)) {
				TurnOff("Compute\\GpuGrass.spv / GpuGrassNearVS.spv / GpuGrassFarVS.spv missing");
				return false;
			}
			const NVR_EXT_BINDING_DESC vsBindings[] = {
				{ 0, 0, NVR_EXT_BIND_UNIFORM_BUFFER, SlotFrame,  NVR_EXT_VIEW_2D, FALSE, 0 },
				{ 0, 3, NVR_EXT_BIND_STORAGE_BUFFER, SlotDraws,  NVR_EXT_VIEW_2D, FALSE, 0 },
				{ 0, 4, NVR_EXT_BIND_STORAGE_BUFFER, SlotBlades, NVR_EXT_VIEW_2D, FALSE, 0 },
			};
			const NVR_EXT_BINDING_DESC fsBindings[] = {
				{ 0, 6, NVR_EXT_BIND_SAMPLED_IMAGE, SlotSpotShadow, NVR_EXT_VIEW_2D, FALSE, 0 },
			};
			for (int isFar = 0; isFar < 2; isFar++) {
				const std::vector<char>& vs = isFar ? farVs : nearVs;
				NVR_EXT_GEOMETRY_PIPELINE_DESC draw = {};
				draw.Graphics.pVertexSpirv = vs.data();
				draw.Graphics.VertexSpirvSize = (UINT)vs.size();
				draw.Graphics.pFragmentSpirv = fs.data();
				draw.Graphics.FragmentSpirvSize = (UINT)fs.size();
				draw.Graphics.ColorTargetCount = 1;
				draw.Graphics.Blend = NVR_EXT_BLEND_NONE;
				draw.Graphics.ColorWriteMask = 1 | 2 | 4;	// RGB, as the game's grass draws (colorwrite 0x7)
				draw.Graphics.BindingCount = _countof(fsBindings);	// UNOFFICIAL 2026-11-04 the flashlight's shadow map (GpuGrass.frag)
				draw.Graphics.pBindings = fsBindings;
				draw.Graphics.pDebugName = isFar ? "GpuGrassFar" : "GpuGrassNear";
				draw.VertexBindingCount = _countof(vsBindings);
				draw.pVertexBindings = vsBindings;
				if (FAILED(Geometry->CreateGeometryPipeline(&draw, isFar ? &FarPipeline : &NearPipeline)) || !(isFar ? FarPipeline : NearPipeline)) {
					TurnOff("a strand pipeline was refused (DXVK's log says why)");
					return false;
				}
			}
			// UNOFFICIAL 2026-11-04 the strands into the flashlight's shadow map: the GG_CASTER vertex shaders, the distance over the reach in R
			// (no bindings in the fragment stage). Missing or refused: the strands just cast no flashlight shadow.
			std::vector<char> casterFs, nearCasterVs, farCasterVs;
			if (DxvkCompute::LoadSpirv("GpuGrassCaster", casterFs) && DxvkCompute::LoadSpirv("GpuGrassNearCasterVS", nearCasterVs) && DxvkCompute::LoadSpirv("GpuGrassFarCasterVS", farCasterVs)) {
				for (int isFar = 0; isFar < 2; isFar++) {
					const std::vector<char>& vs = isFar ? farCasterVs : nearCasterVs;
					NVR_EXT_GEOMETRY_PIPELINE_DESC draw = {};
					draw.Graphics.pVertexSpirv = vs.data();
					draw.Graphics.VertexSpirvSize = (UINT)vs.size();
					draw.Graphics.pFragmentSpirv = casterFs.data();
					draw.Graphics.FragmentSpirvSize = (UINT)casterFs.size();
					draw.Graphics.ColorTargetCount = 1;
					draw.Graphics.Blend = NVR_EXT_BLEND_NONE;
					draw.Graphics.ColorWriteMask = 1;	// R: the map's value
					draw.Graphics.pDebugName = isFar ? "GpuGrassFarCaster" : "GpuGrassNearCaster";
					draw.VertexBindingCount = _countof(vsBindings);
					draw.pVertexBindings = vsBindings;
					if (FAILED(Geometry->CreateGeometryPipeline(&draw, isFar ? &FarCasterPipeline : &NearCasterPipeline))) (isFar ? FarCasterPipeline : NearCasterPipeline) = nullptr;
				}
			}
			Logger::Log("UNOFFICIAL GPU grass: flashlight shadow casters %s", NearCasterPipeline && FarCasterPipeline ? "ready" : "not made (no GpuGrass*Caster*.spv, or refused): the strands cast no flashlight shadow");
			// UNOFFICIAL 2026-11-17 fast-restart: the strands' records for SunFar (the captured normal and the MaterialBuffer; RenderStrands, while
			// CapturedNormals::GrassForSunFar). Missing or refused: SunFar shades the strands by the normal rebuilt from depth, as before.
			std::vector<char> recordsFs, nearRecordsVs, farRecordsVs;
			if (DxvkCompute::LoadSpirv("GpuGrassRecords", recordsFs) && DxvkCompute::LoadSpirv("GpuGrassNearRecordsVS", nearRecordsVs) && DxvkCompute::LoadSpirv("GpuGrassFarRecordsVS", farRecordsVs)) {
				for (int isFar = 0; isFar < 2; isFar++) {
					const std::vector<char>& vs = isFar ? farRecordsVs : nearRecordsVs;
					NVR_EXT_GEOMETRY_PIPELINE_DESC draw = {};
					draw.Graphics.pVertexSpirv = vs.data();
					draw.Graphics.VertexSpirvSize = (UINT)vs.size();
					draw.Graphics.pFragmentSpirv = recordsFs.data();
					draw.Graphics.FragmentSpirvSize = (UINT)recordsFs.size();
					draw.Graphics.ColorTargetCount = 2;
					draw.Graphics.Blend = NVR_EXT_BLEND_NONE;
					draw.Graphics.ColorWriteMask = 0;	// all four channels of both
					draw.Graphics.pDebugName = isFar ? "GpuGrassFarRecords" : "GpuGrassNearRecords";
					draw.VertexBindingCount = _countof(vsBindings);
					draw.pVertexBindings = vsBindings;
					if (FAILED(Geometry->CreateGeometryPipeline(&draw, isFar ? &FarRecordsPipeline : &NearRecordsPipeline))) (isFar ? FarRecordsPipeline : NearRecordsPipeline) = nullptr;
				}
			}
			Logger::Log("UNOFFICIAL GPU grass: records for SunFar %s", NearRecordsPipeline && FarRecordsPipeline ? "ready" : "not made (no GpuGrass*Records*.spv, or refused)");

			if (!MakeBuffer(sizeof(FrameBlock), NVR_EXT_BUFFER_UNIFORM | NVR_EXT_BUFFER_TRANSFER_DST, "GpuGrass frame", FrameBuf) ||
				!MakeBuffer(kMaxDraws * sizeof(DrawRec), NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "GpuGrass draws", DrawBuf) ||
				!MakeBuffer(kStatsBytes, NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_INDIRECT | NVR_EXT_BUFFER_TRANSFER_DST | NVR_EXT_BUFFER_TRANSFER_SRC, "GpuGrass counts", ArgsBuf)) {
				TurnOff("the frame / draws / counts buffers could not be made");
				return false;
			}
			if (Readback && FAILED(Readback->CreateReadbackBuffer(kStatsBytes, "GpuGrass counts readback", &ReadbackBuf))) ReadbackBuf = nullptr;
			Logger::Log("UNOFFICIAL GPU grass: ready (Vegas Shaders DXVK scene geometry passes)%s", ReadbackBuf ? "" : "; no readback (no counts in the log)");
		}

		return EnsureBladeCapacity();
	}

	// The strand lists: MaxBlades, or more when the grass asks for it (BladeFloor).
	bool EnsureBladeCapacity() {
		const UINT blades = (std::max)((UINT)(std::min)((std::max)(S.MaxBlades, 4096), 2097152), (std::min)(BladeFloor, kMaxBladesCap));
		if (blades != BladeCapacity) {
			ID3D9NvrExtBuffer* made = nullptr;
			if (!MakeBuffer(blades * 2 * 48, NVR_EXT_BUFFER_STORAGE, "GpuGrass strands", made)) {
				if (BladeBuf && blades > BladeCapacity) {	// growing failed (memory): keep the lists there are, the budget thins to fit them
					Logger::Log("UNOFFICIAL GPU grass: the strand lists could not grow to %u (memory?): they stay at %u, crowded clumps get fewer strands", blades, BladeCapacity);
					BladeFloor = BladeCapacity;
					BladeGrowFailed = true;
					return true;
				}
				TurnOff("the strand buffer could not be made");
				return false;
			}
			DxvkCompute::Drop(BladeBuf);
			BladeBuf = made;
			Logger::Log("UNOFFICIAL GPU grass: room for %u near + %u far strands (%u MB)%s", blades, blades, blades * 2 * 48 / (1024 * 1024),
				BladeCapacity && blades > BladeCapacity ? " (grown: the grass in view asked for more than [Shaders.Grass.GPUGrass] MaxBlades)" : "");
			BladeCapacity = blades;
		}
		return true;
	}
	// A power of two at least n (n <= 2^31).
	UINT RoundUpPow2(UINT n) { UINT p = 4096; while (p < n && p < 0x80000000u) p <<= 1; return p; }

	bool EnsureTuftCapacity(UINT tufts) {
		if (tufts <= TuftCapacity) return true;
		UINT cap = TuftCapacity ? TuftCapacity : 16384;
		while (cap < tufts) cap *= 2;
		if (!MakeBuffer(cap * 16, NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "GpuGrass tufts", TuftBuf) ||
			!MakeBuffer(cap * 4, NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "GpuGrass tuft draws", TuftDrawBuf)) {
			TuftCapacity = 0;
			return false;
		}
		TuftCapacity = cap;
		return true;
	}

	// The pass's geometry must stand at the world origin (the instance positions are then world positions, as the game's grass is).
	bool AtOrigin(NiGeometry* geometry) {
		const NiTransform& t = geometry->m_worldTransform;
		if (fabsf(t.pos.x) + fabsf(t.pos.y) + fabsf(t.pos.z) > 0.5f || fabsf(t.scale - 1.0f) > 1e-3f) return false;
		for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++)
			if (fabsf(t.rot.data[r][c] - (r == c ? 1.0f : 0.0f)) > 1e-3f) return false;
		return true;
	}

	// Records one card draw's tufts (true), or leaves it to the game (false).
	bool Catch(IDirect3DDevice9* device, UINT numVertices) {
		NiGeometry* geometry = ArmPass ? *(NiGeometry**)ArmPass : nullptr;
		if (!geometry || !geometry->geomData) return false;
		if (!(NewGrass::LastVariant == '0' || NewGrass::LastVariant == '2')) { StatNormals++; return false; }	// 001 / 003 light real meshes
		if (!AtOrigin(geometry)) { StatMoved++; return false; }
		const NewGrass::Model& model = NewGrass::GetModel(geometry);
		if (!model.Card) { StatNotCard++; return false; }
		IDirect3DBaseTexture9* texture = TheRenderManager->renderState->GetTexture(0);
		const NewGrass::Ramp& ramp = NewGrass::GetRamp(device, texture, geometry->geomData, model);
		if (!ramp.Cutout) { StatNotCard++; return false; }
		const NiPoint4* liveInst = nullptr;
		UInt32 liveTufts = 0u;
		unsigned tufts = 0u;
		if (TryReadTallGrassGroup(geometry, liveInst, liveTufts)) {
			tufts = (std::min)((unsigned)liveTufts, NewGrass::kTufts);
		} else {
			TallGrassShader* shader = TallGrassShader::GetShader();
			if (!shader || !shader->pInstanceData) return false;
			liveInst = shader->pInstanceData;
			const unsigned fromVertices = model.VertsPerModel ? numVertices / model.VertsPerModel : 0;
			tufts = shader->ucInstanceCount;
			if (fromVertices && tufts > fromVertices) tufts = fromVertices;
			if (tufts == 0 || tufts > NewGrass::kTufts) tufts = (std::min)(fromVertices, NewGrass::kTufts);
		}
		if (!liveInst || tufts == 0) return false;
		if (Draws.size() >= kMaxDraws || Tufts.size() + tufts > kMaxTufts) { StatFull++; return false; }
		float c[16][4];
		if (FAILED(device->GetVertexShaderConstantF(0, &c[0][0], 16))) return false;
		if (!HaveGlobals) {
			memcpy(Globals, c, sizeof(Globals));
			ZFuncCache = TheRenderManager->renderState->GetRenderState(D3DRS_ZFUNC);
			if (FAILED(device->GetRenderState(D3DRS_ZFUNC, &ZFuncDevice))) ZFuncDevice = 0;
			HaveGlobals = true;
		}
		else if (memcmp(Globals[9], c[9], 4 * 4 * sizeof(float))) { StatMoved++; return false; }	// another transform than the first draw's
		// UNOFFICIAL 2026-11-16 grass-cull: the cull pass splits a mixed draw at the FIRST caught draw's fade start (c5.z, f.fade.x) and the
		// card shader draws the rest at its own: a draw with another fade start would leave a band of tufts with neither. Left to the game.
		else if (Globals[5][2] != c[5][2] || Globals[5][3] != c[5][3]) { StatMoved++; return false; }

		DrawRec r = {};
		r.shape[0] = model.Height * ramp.Top; r.shape[1] = model.Width; r.shape[2] = model.SwayA; r.shape[3] = model.SwayB;
		r.scaleMask[0] = c[2][0]; r.scaleMask[1] = c[2][1]; r.scaleMask[2] = c[2][2];
		r.scaleMask[3] = (ArmPart == 1 ? 1.0f : 0.0f) + (NewGrass::LastVariant == '2' ? 2.0f : 0.0f);
		// a sparse card (alpha coverage under 15%) gets fewer strands, down to half (NewGrass's FillRef rule)
		r.sun[0] = c[1][0]; r.sun[1] = c[1][1]; r.sun[2] = c[1][2];
		r.sun[3] = (std::min)((std::max)(ramp.Coverage / 0.15f, 0.5f), 1.0f);
		r.ambient[0] = c[6][0]; r.ambient[1] = c[6][1]; r.ambient[2] = c[6][2];
		r.ambient[3] = ramp.Coverage * 2.0f * model.Width * model.Height * ramp.Top;	// the card's opaque area (one card)
		for (int b = 0; b < 4; b++) {	// the bright twig colour per band (what the visible card pixels show) and the silhouette's edge
			r.ramp[b][0] = ramp.Bright[b][0]; r.ramp[b][1] = ramp.Bright[b][1]; r.ramp[b][2] = ramp.Bright[b][2];
			r.ramp[b][3] = (std::min)((std::max)(ramp.Edge[b], 0.05f), 1.0f);
		}
		const UInt32 index = (UInt32)Draws.size();
		Draws.push_back(r);
		const D3DXVECTOR4* inst = (const D3DXVECTOR4*)liveInst;
		Tufts.insert(Tufts.end(), inst, inst + tufts);
		TuftDraw.insert(TuftDraw.end(), tufts, index);
		return true;
	}

	HRESULT STDMETHODCALLTYPE DrawHook(IDirect3DDevice9* device, D3DPRIMITIVETYPE type, INT base, UINT minIndex, UINT numVertices, UINT start, UINT count) {
		if (!Armed) return Next(device, type, base, minIndex, numVertices, start, count);
		if (Replaced) {	// the rest of a caught pass (strip arrays): swallowed with its first draw, or the card kept
			if (S.KeepCards) return Next(device, type, base, minIndex, numVertices, start, count);
			StatSwallowed++;
			return D3D_OK;
		}
		if (!Catch(device, numVertices)) { StatLetThrough++; Armed = false; return Next(device, type, base, minIndex, numVertices, start, count); }
		Replaced = true;
		StatCaught++;
		if (S.KeepCards) return Next(device, type, base, minIndex, numVertices, start, count);
		return D3D_OK;
	}

	void Unhook(IDirect3DDevice9* device) {
		if (!Hooked || !device) return;
		void** table = *(void***)device;
		if (table[82] == (void*)&DrawHook) {
			DWORD old = 0;
			if (VirtualProtect(&table[82], sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) {
				table[82] = (void*)Next;
				VirtualProtect(&table[82], sizeof(void*), old, &old);
			}
		}
		Hooked = false;
	}

	// The point the clip rows put at clip x = y = w = 0: the eye, in the grass's own world space (exact, whatever space it is).
	bool EyeFromRows(const float rows[4][4], double eye[3]) {
		const double a[3][3] = { { rows[0][0], rows[0][1], rows[0][2] }, { rows[1][0], rows[1][1], rows[1][2] }, { rows[3][0], rows[3][1], rows[3][2] } };
		const double b[3] = { -rows[0][3], -rows[1][3], -rows[3][3] };
		const double det = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) + a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
		if (!(fabs(det) > 1e-12)) return false;
		for (int k = 0; k < 3; k++) {	// Cramer's rule
			double m[3][3];
			for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) m[r][c] = c == k ? b[r] : a[r][c];
			eye[k] = (m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0])) / det;
		}
		return true;
	}

	// The GPU's counts of a frame a few frames ago (the readback never waits). Every tuft's own clump ends in exactly one of: drawn,
	// outside the view, past the fade start; if those add up to fewer than the tufts uploaded, the cull pass did not see its input
	// (2026-10-27: a binding clash made it see 1 of 4104): twice in a row, the feature turns itself off so the cards come back.
	void LogCounts() {
		if (!ReadbackBuf || !ReadbackPending) return;
		UInt32 counts[kStatsBytes / 4];
		if (Readback->TryReadback(ReadbackBuf, 0, kStatsBytes, counts) != S_OK) return;
		ReadbackPending = false;
		ReadbackCount++;
		const UInt32 seen = counts[8] + counts[9] + counts[12];
		{	// UNOFFICIAL 2026-11-16 grass-cull: a list asked for more than it holds: grow both to that (from the next frame on)
			const UInt32 asked = (std::max)(counts[16], counts[17]);
			if (asked > BladeCapacity && BladeFloor < kMaxBladesCap && !BladeGrowFailed) BladeFloor = (std::min)((std::max)(BladeFloor, RoundUpPow2(asked)), kMaxBladesCap);
		}
		if (counts[11] > 0 && ReadbackWarned < 10) {	// UNOFFICIAL 2026-11-16 grass-cull: strands lost although the budget ran (more clumps than room)
			ReadbackWarned++;
			Logger::Log("[WARNING] UNOFFICIAL GPU grass: frame %u: %u strands did not fit their list (%u near clumps, %u far clumps for room for %u each: more clumps than the lists can hold, %u at most, or growing them failed); those clumps showed nothing",
				ReadbackFrame, counts[11], counts[18], counts[19], BladeCapacity, kMaxBladesCap);
		}
		const bool bad = ReadbackTufts > 0 && seen < ReadbackTufts;
		if (ReadbackCount <= 3 || ReadbackCount % 60 == 0 || (S.Log && ReadbackCount % 5 == 0) || (S.Log >= 2 && DiagLines < 40000) || bad)
			Logger::Log("UNOFFICIAL GPU grass: frame %u counts (GPU): %u tufts uploaded, %u clumps drawn, %u outside the view, %u tufts past the fade start (cards); strands near %u, far %u, %u did not fit (MaxBlades); asked near %u, far %u (%u / %u clumps), %u clumps thinned to fit%s",
				ReadbackFrame, ReadbackTufts, counts[8], counts[9], counts[12], counts[1], counts[5], counts[11], counts[16], counts[17], counts[18], counts[19], counts[13], bad ? " -- THE CULL PASS DID NOT SEE EVERY TUFT" : "");
		BadCounts = bad ? BadCounts + 1 : 0;
		if (BadCounts >= 2) TurnOff("the cull pass saw fewer tufts than were uploaded (twice); the cards are kept");
	}

	// The cull pass and the two indirect draws, into the device's render target and depth buffer as they are now.
	bool RenderStrands(IDirect3DDevice9* device) {
		ID3D9NvrExt* ext = DxvkCompute::Extension();
		const UINT tufts = (UINT)Tufts.size();
		if (!EnsureTuftCapacity(tufts)) { TurnOff("the tuft buffers could not be made"); StrandFail = "the tuft buffers could not be made"; return false; }
		// UNOFFICIAL 2026-11-16 grass-cull: room for one strand of every clump this frame can make (the budget gives each clump its first)
		{
			const UINT clumpsMax = tufts * (UINT)ceilf((std::min)((std::max)(S.Density, 1.0f), 6.0f));
			if (clumpsMax > BladeCapacity && BladeFloor < kMaxBladesCap && !BladeGrowFailed) BladeFloor = (std::min)((std::max)(BladeFloor, RoundUpPow2(clumpsMax)), kMaxBladesCap);
			if (!EnsureBladeCapacity()) { StrandFail = "the strand buffer could not be made"; return false; }
		}

		IDirect3DSurface9* rt = nullptr;
		IDirect3DSurface9* ds = nullptr;
		device->GetRenderTarget(0, &rt);
		device->GetDepthStencilSurface(&ds);
		bool ok = rt && ds;
		StrandFail = ok ? nullptr : "no render target or depth buffer bound";
		D3DSURFACE_DESC rtDesc = {};
		if (ok) ok = SUCCEEDED(rt->GetDesc(&rtDesc));
		D3DVIEWPORT9 vp = {};
		device->GetViewport(&vp);

		FrameBlock f = {};
		double eye[3] = {};
		if (ok && !(ok = EyeFromRows(&Globals[9], eye))) StrandFail = "no eye from the grass matrix";
		if (ok) {
			for (int i = 0; i < 4; i++) {
				const float* r = Globals[9 + i];
				f.rows[i][0] = r[0]; f.rows[i][1] = r[1]; f.rows[i][2] = r[2];
				f.rows[i][3] = (float)((double)r[3] + (double)r[0] * eye[0] + (double)r[1] * eye[1] + (double)r[2] * eye[2]);
			}
			const float density = (std::min)((std::max)(S.Density, 1.0f), 6.0f);
			f.cam[0] = (float)eye[0]; f.cam[1] = (float)eye[1]; f.cam[2] = (float)eye[2]; f.cam[3] = (float)tufts;
			f.sunDir[0] = Globals[0][0]; f.sunDir[1] = Globals[0][1]; f.sunDir[2] = Globals[0][2]; f.sunDir[3] = Globals[7][0];
			memcpy(f.wind, Globals[4], 16);
			f.fade[0] = Globals[5][2]; f.fade[1] = Globals[5][3]; f.fade[2] = density; f.fade[3] = (std::max)(S.ExtraRadius, 0.0f);
			memcpy(f.fogParam, Globals[15], 16);
			memcpy(f.fogColor, Globals[14], 16);
			const float lodFar = (std::max)(S.LodFar, S.LodNear + 1.0f);
			f.lod[0] = S.LodNear; f.lod[1] = 1.0f / (lodFar - S.LodNear); f.lod[2] = (float)S.Blades; f.lod[3] = (float)S.BladesFar;
			f.shape[0] = S.HeightScale; f.shape[1] = S.Coverage; f.shape[2] = (std::min)((std::max)(S.LengthMin, 0.1f), 1.0f); f.shape[3] = S.Spread;
			f.shape2[0] = S.TipReach; f.shape2[1] = S.Kink; f.shape2[2] = S.Droop; f.shape2[3] = S.Bend;
			const float p11 = sqrtf(f.rows[0][0] * f.rows[0][0] + f.rows[0][1] * f.rows[0][1] + f.rows[0][2] * f.rows[0][2]);
			f.shape3[0] = S.Flutter; f.shape3[1] = (std::max)(S.MinPixelWidth, 0.0f);
			// (2026-12-09 audit) pixels across the drawn part: at RenderScale below 1 the viewport is smaller than the target
			const float drawnWidth = (vp.Width && vp.Width <= rtDesc.Width) ? (float)vp.Width : (float)rtDesc.Width;
			f.shape3[2] = p11 > 0.0f ? 2.0f / (p11 * drawnWidth) : 0.0f; f.shape3[3] = (std::max)(S.DetailDistance, 0.0f);
			if (GrassWind::On) memcpy(f.lanes, GrassWind::Lanes, 16);
			f.misc[0] = GrassWind::ClockNow; f.misc[1] = (float)BladeCapacity; f.misc[2] = (float)S.DebugView;
			// UNOFFICIAL 2026-11-17 fast-restart: the volumetric clouds' shadow on the strands' sun with ForwardShadows on (ForwardCloudShadows::Active:
			// the surface shaders take it and SunFar leaves it out), PlantShadows on. The map's uv was worked out at the renderer's camera: moved to
			// the strands' eye here. Off: strength 0, SunFar shades the strands with the rest of the picture, as before.
			if (ForwardCloudShadows::Active && ForwardCloudShadows::PlantShadows && ForwardCloudShadows::Data[3] > 0.0f) {
				const D3DXVECTOR4& camera = TheRenderManager->CameraPosition;
				const float sx = (float)(eye[0] - camera.x), sy = (float)(eye[1] - camera.y), sz = (float)(eye[2] - camera.z);
				f.cloud[0] = ForwardCloudShadows::Data[0] + (sx - ForwardCloudShadows::Light[0] * sz) * ForwardCloudShadows::Data[2];
				f.cloud[1] = ForwardCloudShadows::Data[1] + (sy - ForwardCloudShadows::Light[1] * sz) * ForwardCloudShadows::Data[2];
				f.cloud[2] = ForwardCloudShadows::Data[2]; f.cloud[3] = ForwardCloudShadows::Data[3];
				f.cloudLight[0] = ForwardCloudShadows::Light[0]; f.cloudLight[1] = ForwardCloudShadows::Light[1];
			}
			f.cloudLight[2] = CapturedNormals::V2Compiled ? 4.5f : 0.5f;	// (2026-11-17) the records' grass mark (GRASS23x000TMS.pso capturedPad2.g)
			f.cloudLight[3] = 7.0f;	// and class (ground cover, the card grass's default)
			f.look[0] = S.Variation; f.look[1] = S.TipLift; f.look[2] = S.Saturation;
			// UNOFFICIAL 2026-11-04 the player's bend ([Shaders.Grass.Interaction], effects/Grass/Grass.cpp), as the card grass bends: the origin
			// relative to this frame's camera (eye, from the grass matrix), 1 / reach, the push per unit of height (0 while nothing bends).
			if (const GrassShaders* grass = TheShaderManager->Shaders.Grass) {
				f.bend[0] = (float)((double)grass->BendCentre.x - eye[0]); f.bend[1] = (float)((double)grass->BendCentre.y - eye[1]);
				f.bend[2] = 1.0f / (std::max)(grass->Interaction.Radius, 1.0f); f.bend[3] = grass->Enabled ? grass->BendPush : 0.0f;
			}
			// UNOFFICIAL 2026-11-04 [Shaders.Grass.Main] Brightness and NightBrightness (eased by the day / night curve, Grass.cpp), as the card
			// grass takes them (GRASS23x000TMS.pso: both on its lit colour; GPU grass has no lamps or highlight): one factor, made a gamma-space one
			// with linear lighting on (the cards multiply in linear light, the strands light in the stored curve).
			float brightness = 1.0f;
			if (const GrassShaders* grass = TheShaderManager->Shaders.Grass) brightness = (std::max)(grass->Constants.Brightness.x * grass->Constants.Brightness.y, 0.0f);
			if (const PBRShaders* pbr = TheShaderManager->Shaders.PBR) if (pbr->Constants.Linear.x > 1.0f) brightness = powf(brightness, pbr->Constants.Linear.y);
			f.look[3] = brightness;
			// UNOFFICIAL 2026-11-04 the grass lamps ([Shaders.Grass.Lights]): the card shaders' lamps (camera-relative to the renderer's camera)
			// moved to this frame's camera (eye), and Brightness alone for them (gamma space with linear lighting, as above).
			if (const GrassShaders* grass = TheShaderManager->Shaders.Grass) {
				const int lamps = grass->Enabled ? (std::min)((int)grass->Constants.LightData.x, (int)GrassShaders::MaxGrassLights) : 0;
				const D3DXVECTOR4& camera = TheRenderManager->CameraPosition;
				for (int i = 0; i < lamps; i++) {
					const D3DXVECTOR4& p = grass->LightPosition[i];
					f.lampPos[i][0] = (float)((double)p.x + camera.x - eye[0]); f.lampPos[i][1] = (float)((double)p.y + camera.y - eye[1]);
					f.lampPos[i][2] = (float)((double)p.z + camera.z - eye[2]); f.lampPos[i][3] = p.w;
					memcpy(f.lampColor[i], &grass->LightColor[i], 16);
				}
				float lampBrightness = (std::max)(grass->Constants.Brightness.x, 0.0f);
				if (const PBRShaders* pbr = TheShaderManager->Shaders.PBR) if (pbr->Constants.Linear.x > 1.0f) lampBrightness = powf(lampBrightness, pbr->Constants.Linear.y);
				f.lampData[0] = (float)lamps; f.lampData[1] = grass->Constants.LightData.y; f.lampData[2] = lampBrightness;
				// UNOFFICIAL 2026-11-04 the deferred flashlight: moved to this frame's camera as the lamps, times Brightness (linear, as the cards
				// multiply it), added in linear light through misc.w's gamma (1 with linear lighting off, as the cards then add it as it is)
				if (grass->Enabled && grass->Spot[0].w > 0.0f) {
					const D3DXVECTOR4& s = grass->Spot[0];
					f.spot[0][0] = (float)((double)s.x + camera.x - eye[0]); f.spot[0][1] = (float)((double)s.y + camera.y - eye[1]);
					f.spot[0][2] = (float)((double)s.z + camera.z - eye[2]); f.spot[0][3] = s.w;
					memcpy(f.spot[1], &grass->Spot[1], 16);
					const float b = (std::max)(grass->Constants.Brightness.x, 0.0f);
					f.spot[2][0] = grass->Spot[2].x * b; f.spot[2][1] = grass->Spot[2].y * b; f.spot[2][2] = grass->Spot[2].z * b; f.spot[2][3] = grass->Spot[2].w;
					f.misc[3] = 1.0f;
					f.spotShadowParams[3] = grass->SpotFalloff.x;	// the beam's Falloff (with or without its shadow)
					if (const PBRShaders* pbr = TheShaderManager->Shaders.PBR) if (pbr->Constants.Linear.x > 1.0f) f.misc[3] = pbr->Constants.Linear.x;
					// its shadow (GrassShaders::SpotShadow, as the card grass): the map's matrix as drawn this frame, which takes points relative to
					// the renderer's camera (a strand point is relative to this frame's eye: the shift is eye - camera)
					if (grass->SpotShadow.x > 0.5f && grass->SpotShadow.y > 0.0f) {
						memcpy(f.spotShadowRows, &TheShaderManager->SpotLightWorldToLightMatrix[0], sizeof(f.spotShadowRows));
						f.spotShadowShift[0] = (float)(eye[0] - camera.x); f.spotShadowShift[1] = (float)(eye[1] - camera.y);
						f.spotShadowShift[2] = (float)(eye[2] - camera.z); f.spotShadowShift[3] = 1.0f;
						f.spotShadowParams[0] = grass->SpotShadow.z; f.spotShadowParams[1] = grass->SpotShadow.w; f.spotShadowParams[2] = 1.0f / grass->SpotShadow.y;
					}
				}
			}
			// the side planes: w + x >= 0, w - x >= 0, w + y >= 0, w - y >= 0 (D3D clip space), normalized
			for (int p = 0; p < 4; p++) {
				const int axis = p < 2 ? 0 : 1;
				const float sign = (p & 1) ? -1.0f : 1.0f;
				float n[4];
				for (int k = 0; k < 4; k++) n[k] = f.rows[3][k] + sign * f.rows[axis][k];
				const float len = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
				for (int k = 0; k < 4; k++) f.planes[p][k] = len > 0.0f ? n[k] / len : 0.0f;
			}
		}

		const UInt32 init[kStatsBytes / 4] = { 15, 0, 0, 0, 3, 0, 0, 0 };	// (the rest 0: the counters and the count pass's sums)
		if (ok) ok = SUCCEEDED(ext->UpdateBuffer(FrameBuf, 0, sizeof(f), &f)) && Upload(DrawBuf, Draws.data(), (UINT)(Draws.size() * sizeof(DrawRec))) &&
			Upload(TuftBuf, Tufts.data(), tufts * 16) && Upload(TuftDrawBuf, TuftDraw.data(), tufts * 4) &&
			SUCCEEDED(ext->UpdateBuffer(ArgsBuf, 0, kStatsBytes, init));
		if (!ok && !StrandFail) StrandFail = "an upload failed";
		// UNOFFICIAL 2026-11-04 kept for the next frame's flashlight casters (DrawFlashlightCasters): its strands are where this frame put them
		if (ok) { LastBlock = f; memcpy(LastEye, eye, sizeof(LastEye)); LastBlockFrame = TheFrameRateManager->FrameNumber; }

		if (ok) {
			Occlusion::GpuHizInfo hizInfo = {};
			Occlusion::GetPrevGpuHiz(eye, hizInfo);
			struct HizPush {
				float origin[4], side[4], up[4], fwd[4], dim[4];
				UINT lvl[6][4];
			} hizPush = {};
			static_assert(sizeof(HizPush) == 176, "HizPush size");
			if (hizInfo.active) {
				const auto& pv = hizInfo.prevView;
				const float w0 = (float)hizInfo.lvl[0].w, h0 = (float)hizInfo.lvl[0].h;
				const float fu = w0 / (pv.r - pv.l), fv = h0 / (pv.t - pv.b);
				hizPush.origin[0] = hizInfo.camDelta[0]; hizPush.origin[1] = hizInfo.camDelta[1]; hizPush.origin[2] = hizInfo.camDelta[2]; hizPush.origin[3] = 1.0f;
				hizPush.side[0] = pv.side[0] * fu; hizPush.side[1] = pv.side[1] * fu; hizPush.side[2] = pv.side[2] * fu; hizPush.side[3] = -pv.l * fu;
				hizPush.up[0] = pv.up[0] * (-fv); hizPush.up[1] = pv.up[1] * (-fv); hizPush.up[2] = pv.up[2] * (-fv); hizPush.up[3] = pv.t * fv;
				hizPush.fwd[0] = pv.fwd[0]; hizPush.fwd[1] = pv.fwd[1]; hizPush.fwd[2] = pv.fwd[2]; hizPush.fwd[3] = pv.n;
				hizPush.dim[0] = w0; hizPush.dim[1] = h0;
				for (int k = 0; k < 6; k++) { hizPush.lvl[k][0] = hizInfo.lvl[k].off; hizPush.lvl[k][1] = hizInfo.lvl[k].w; hizPush.lvl[k][2] = hizInfo.lvl[k].h; }
			}
			ID3D9NvrExtBuffer* hizBuf = hizInfo.buf ? hizInfo.buf : ArgsBuf;
			if (!hizInfo.buf) hizPush.origin[3] = 0.0f;
			const UINT clumps = (UINT)ceilf((std::min)((std::max)(S.Density, 1.0f), 6.0f));
			const UINT groups = (std::min)((tufts * clumps + 63) / 64, 65535u);
			const NVR_EXT_RESOURCE_BINDING cullRes[] = {
				{ SlotFrame,    NVR_EXT_BIND_UNIFORM_BUFFER, FrameBuf, 0, 0, 0, FALSE },
				{ SlotTufts,    NVR_EXT_BIND_STORAGE_BUFFER, TuftBuf, 0, 0, 0, FALSE },
				{ SlotTuftDraw, NVR_EXT_BIND_STORAGE_BUFFER, TuftDrawBuf, 0, 0, 0, FALSE },
				{ SlotDraws,    NVR_EXT_BIND_STORAGE_BUFFER, DrawBuf, 0, 0, 0, FALSE },
				{ SlotBlades,   NVR_EXT_BIND_STORAGE_BUFFER, BladeBuf, 0, 0, 0, FALSE },
				{ SlotArgs,     NVR_EXT_BIND_STORAGE_BUFFER, ArgsBuf, 0, 0, 0, FALSE },
				{ SlotCloud,    NVR_EXT_BIND_SAMPLED_IMAGE,  CloudMap(), 0, 0, 0, FALSE },	// (2026-11-17; read only while f.cloud.w > 0)
				{ SlotHiz,      NVR_EXT_BIND_STORAGE_BUFFER, hizBuf, 0, 0, 0, FALSE },	// (2026-12-02 Hi-Z occlusion)
			};
			NVR_EXT_DISPATCH_DESC dispatch = {};
			dispatch.BindingCount = _countof(cullRes);
			dispatch.pBindings = cullRes;
			dispatch.pPushData = &hizPush;
			dispatch.PushDataSize = sizeof(hizPush);
			dispatch.GroupsX = groups;
			dispatch.GroupsY = dispatch.GroupsZ = 1;
			// UNOFFICIAL 2026-11-16 grass-cull: first what every visible clump asks of its list (the cull pass reads the sums: a list that
			// would overflow thins its clumps instead of dropping the last ones). A refused count dispatch only loses the budget.
			if (CountPipeline) {
				dispatch.pPipeline = CountPipeline;
				if (FAILED(ext->Dispatch(&dispatch))) { CountPipeline = nullptr; Logger::Log("UNOFFICIAL GPU grass: the count dispatch failed: no strand budget from now on"); }
			}
			dispatch.pPipeline = CullPipeline;
			if (FAILED(ext->Dispatch(&dispatch))) { TurnOff("the cull dispatch failed (DXVK's log says why)"); ok = false; StrandFail = "the cull dispatch failed"; }
		}

		if (ok) {
			// The compare: the device's (what the game's own grass draws test with), checked against the projection the strands use: a
			// reversed depth buffer (z/w falls with distance) needs GREATER(EQUAL), a normal one LESS(EQUAL). If the two disagree, the
			// projection wins (it is what the strands' depth is made of).
			double fwd[3] = { f.rows[3][0], f.rows[3][1], f.rows[3][2] };
			const double fl = sqrt(fwd[0] * fwd[0] + fwd[1] * fwd[1] + fwd[2] * fwd[2]);
			auto depthAt = [&](double d) {
				double p[3] = { fwd[0] / fl * d, fwd[1] / fl * d, fwd[2] / fl * d };
				const double z = f.rows[2][0] * p[0] + f.rows[2][1] * p[1] + f.rows[2][2] * p[2] + f.rows[2][3];
				const double w = f.rows[3][0] * p[0] + f.rows[3][1] * p[1] + f.rows[3][2] * p[2] + f.rows[3][3];
				return w > 0.0 ? z / w : 0.0;
			};
			const bool reversed = fl > 0.0 && depthAt(100.0) > depthAt(10000.0);
			const bool deviceGreater = ZFuncDevice == D3DCMP_GREATER || ZFuncDevice == D3DCMP_GREATEREQUAL;
			const bool deviceLess = ZFuncDevice == D3DCMP_LESS || ZFuncDevice == D3DCMP_LESSEQUAL;
			const bool agree = reversed ? deviceGreater : deviceLess;
			const NVR_EXT_COMPARE compare = agree ? (NVR_EXT_COMPARE)(ZFuncDevice - 1) : (reversed ? NVR_EXT_COMPARE_GREATER_EQUAL : NVR_EXT_COMPARE_LESS_EQUAL);
			if (Frames <= 3 || (S.Log >= 2 && Frames % 30 == 0)) {
				D3DSURFACE_DESC dsDesc = {};
				ds->GetDesc(&dsDesc);
				Logger::Log("UNOFFICIAL GPU grass: frame %u: drawn into target %ux%u format %u samples %u, depth %ux%u format %u samples %u, viewport %u %u %ux%u z %.2f-%.2f; "
					"depth compare: device ZFUNC %u, the game's cache %u, the projection is %s -> %s%s",
					Frames, rtDesc.Width, rtDesc.Height, (unsigned)rtDesc.Format, (unsigned)rtDesc.MultiSampleType, dsDesc.Width, dsDesc.Height, (unsigned)dsDesc.Format,
					(unsigned)dsDesc.MultiSampleType, vp.X, vp.Y, vp.Width, vp.Height, vp.MinZ, vp.MaxZ, ZFuncDevice, ZFuncCache, reversed ? "reversed (near = 1)" : "normal (near = 0)",
					compare == NVR_EXT_COMPARE_GREATER_EQUAL ? "GREATER_EQUAL" : compare == NVR_EXT_COMPARE_GREATER ? "GREATER" : compare == NVR_EXT_COMPARE_LESS_EQUAL ? "LESS_EQUAL" : compare == NVR_EXT_COMPARE_LESS ? "LESS" : "other",
					agree ? "" : " (the device's compare disagreed with the projection: the projection's used)");
			}
			NVR_EXT_DEPTH_STENCIL depth = {};
			depth.pResource = ds;
			depth.DepthTest = TRUE;
			depth.DepthWrite = TRUE;
			depth.DepthCompare = compare;
			// UNOFFICIAL 2026-11-04 the flashlight's shadow map for the fragment shader (bound always; read only while the frame block says it is
			// there); without it at all (no ShadowsExteriors) the depth buffer stands in, never read
			IDirect3DBaseTexture9* spotShadow = TheShaderManager->Effects.ShadowsExteriors ? TheShaderManager->Effects.ShadowsExteriors->Textures.ShadowSpotlightTexture[0] : nullptr;
			if (!spotShadow) { std::string depthName = "TESR_DepthBuffer"; IDirect3DBaseTexture9** slot = TheTextureManager->GetTextureSlotByName(depthName); spotShadow = slot ? *slot : nullptr; }
			const NVR_EXT_RESOURCE_BINDING drawRes[] = {
				{ SlotFrame,  NVR_EXT_BIND_UNIFORM_BUFFER, FrameBuf, 0, 0, 0, FALSE },
				{ SlotDraws,  NVR_EXT_BIND_STORAGE_BUFFER, DrawBuf, 0, 0, 0, FALSE },
				{ SlotBlades, NVR_EXT_BIND_STORAGE_BUFFER, BladeBuf, 0, 0, 0, FALSE },
				{ SlotSpotShadow, NVR_EXT_BIND_SAMPLED_IMAGE, spotShadow, 0, 0, 0, FALSE },
			};
			const bool vpInside = vp.Width && vp.Height && vp.X + vp.Width <= rtDesc.Width && vp.Y + vp.Height <= rtDesc.Height;
			for (int isFar = 0; isFar < 2 && ok; isFar++) {
				NVR_EXT_GEOMETRY_SCENE_DESC draw = {};
				draw.Geometry.Draw.pPipeline = isFar ? FarPipeline : NearPipeline;
				draw.Geometry.Draw.TargetCount = 1;
				draw.Geometry.Draw.Targets[0].pResource = rt;
				if (vpInside) {
					draw.Geometry.Draw.ViewportX = (INT)vp.X; draw.Geometry.Draw.ViewportY = (INT)vp.Y;
					draw.Geometry.Draw.ViewportWidth = vp.Width; draw.Geometry.Draw.ViewportHeight = vp.Height;
				}
				draw.Geometry.Draw.BindingCount = _countof(drawRes);
				draw.Geometry.Draw.pBindings = drawRes;
				draw.pDepthStencil = &depth;
				draw.CullMode = NVR_EXT_CULL_NONE;
				draw.Multisample = TRUE;	// the game's MSAA: the strands are rasterized at the scene's own sample count
				draw.pIndirectArgs = ArgsBuf;
				draw.IndirectOffset = isFar ? 16 : 0;
				if (FAILED(Scene->DrawGeometryScene(&draw))) { TurnOff("a strand draw failed (DXVK's log says why)"); ok = false; StrandFail = "a strand draw failed"; }
			}
			// UNOFFICIAL 2026-11-17 fast-restart (docs/next/FAST-RESTART.md section 3): the strands' records for SunFar, while the grass writes its
			// records for it (CapturedNormals::GrassForSunFar): the same strands once more into the captured normal and the MaterialBuffer
			// (GpuGrassRecords.frag), only where they are what the depth buffer shows (the strands' own compare, no depth write), in the main
			// list's span (the capture's targets are this frame's), when both are the scene target's size and sample count.
			IDirect3DSurface9* recordTargets[2] = { CapturedNormals::DrawSurface(), CapturedNormals::MaterialDrawSurface() };
			D3DSURFACE_DESC n0 = {}, n1 = {};
			const bool records = ok && NearRecordsPipeline && FarRecordsPipeline && CapturedNormals::GrassForSunFar && CapturedNormals::InSpan &&
				recordTargets[0] && recordTargets[1] && SUCCEEDED(recordTargets[0]->GetDesc(&n0)) && SUCCEEDED(recordTargets[1]->GetDesc(&n1)) &&
				n0.Width == rtDesc.Width && n0.Height == rtDesc.Height && n0.MultiSampleType == rtDesc.MultiSampleType &&
				n1.Width == rtDesc.Width && n1.Height == rtDesc.Height && n1.MultiSampleType == rtDesc.MultiSampleType;
			if (records) {
				NVR_EXT_DEPTH_STENCIL test = depth;
				test.DepthWrite = FALSE;
				const NVR_EXT_RESOURCE_BINDING recordRes[] = {	// (the vertex stage's only: the records' fragment shader binds nothing)
					{ SlotFrame,  NVR_EXT_BIND_UNIFORM_BUFFER, FrameBuf, 0, 0, 0, FALSE },
					{ SlotDraws,  NVR_EXT_BIND_STORAGE_BUFFER, DrawBuf, 0, 0, 0, FALSE },
					{ SlotBlades, NVR_EXT_BIND_STORAGE_BUFFER, BladeBuf, 0, 0, 0, FALSE },
				};
				for (int isFar = 0; isFar < 2 && ok; isFar++) {
					NVR_EXT_GEOMETRY_SCENE_DESC draw = {};
					draw.Geometry.Draw.pPipeline = isFar ? FarRecordsPipeline : NearRecordsPipeline;
					draw.Geometry.Draw.TargetCount = 2;
					draw.Geometry.Draw.Targets[0].pResource = recordTargets[0];
					draw.Geometry.Draw.Targets[1].pResource = recordTargets[1];
					if (vpInside) {
						draw.Geometry.Draw.ViewportX = (INT)vp.X; draw.Geometry.Draw.ViewportY = (INT)vp.Y;
						draw.Geometry.Draw.ViewportWidth = vp.Width; draw.Geometry.Draw.ViewportHeight = vp.Height;
					}
					draw.Geometry.Draw.BindingCount = _countof(recordRes);
					draw.Geometry.Draw.pBindings = recordRes;
					draw.pDepthStencil = &test;
					draw.CullMode = NVR_EXT_CULL_NONE;
					draw.Multisample = TRUE;
					draw.pIndirectArgs = ArgsBuf;
					draw.IndirectOffset = isFar ? 16 : 0;
					if (FAILED(Scene->DrawGeometryScene(&draw))) {
						Logger::Log("UNOFFICIAL GPU grass: a records draw failed (DXVK's log says why): SunFar shades the strands by the normal rebuilt from depth from now on");
						NearRecordsPipeline = FarRecordsPipeline = nullptr;
						break;
					}
				}
				if (NearRecordsPipeline && (++RecordFrames <= 2 || RecordFrames % 3600 == 0))
					Logger::Log("UNOFFICIAL GPU grass: frame %u: the strands' records written for SunFar (their tuft normal into the normals buffer)", Frames);
			}
		}

		// the counts, now and then (the readback never waits: it is read a few frames later)
		if (ok && ReadbackBuf && !ReadbackPending && (Frames <= 3 || Frames % 60 == 0 || S.Log >= 2)) {
			if (SUCCEEDED(Readback->CopyToReadback(ReadbackBuf, 0, ArgsBuf, 0, kStatsBytes))) { ReadbackPending = true; ReadbackFrame = TheFrameRateManager->FrameNumber; ReadbackTufts = tufts; }
		}
		if (rt) rt->Release();
		if (ds) ds->Release();
		return ok;
	}
}

void ReadSettings() {
	const char* s = "Shaders.Grass.GPUGrass";
	S.Enabled = TheSettingManager->GetSettingI(s, "Enabled") != 0;
	S.KeepCards = TheSettingManager->GetSettingI(s, "KeepCards") != 0;
	S.BladeDistance = TheSettingManager->GetSettingF(s, "BladeDistance");
	S.Density = TheSettingManager->GetSettingF(s, "Density");
	S.ExtraRadius = TheSettingManager->GetSettingF(s, "ExtraRadius");
	S.Blades = (std::min)((std::max)(TheSettingManager->GetSettingI(s, "Blades"), 1), 128);
	S.BladesFar = (std::min)((std::max)(TheSettingManager->GetSettingI(s, "BladesFar"), 1), 128);
	S.DetailDistance = TheSettingManager->GetSettingF(s, "DetailDistance");
	S.LodNear = TheSettingManager->GetSettingF(s, "LodNear");
	S.LodFar = TheSettingManager->GetSettingF(s, "LodFar");
	S.Coverage = TheSettingManager->GetSettingF(s, "Coverage");
	S.MinPixelWidth = TheSettingManager->GetSettingF(s, "MinPixelWidth");
	S.HeightScale = TheSettingManager->GetSettingF(s, "HeightScale");
	S.LengthMin = TheSettingManager->GetSettingF(s, "LengthMin");
	S.TipReach = TheSettingManager->GetSettingF(s, "TipReach");
	S.Spread = TheSettingManager->GetSettingF(s, "Spread");
	S.Bend = TheSettingManager->GetSettingF(s, "Bend");
	S.Kink = TheSettingManager->GetSettingF(s, "Kink");
	S.Droop = TheSettingManager->GetSettingF(s, "Droop");
	S.Flutter = TheSettingManager->GetSettingF(s, "Flutter");
	S.Variation = TheSettingManager->GetSettingF(s, "Variation");
	S.TipLift = TheSettingManager->GetSettingF(s, "TipLift");
	S.Saturation = TheSettingManager->GetSettingF(s, "Saturation");
	S.MaxBlades = TheSettingManager->GetSettingI(s, "MaxBlades");
	S.DebugView = TheSettingManager->GetSettingI(s, "DebugView");
	S.Log = TheSettingManager->GetSettingI(s, "Log");
	// UNOFFICIAL 2026-11-16 grass-cull (docs/next/GRASS-CULL.md): the strands are made from GrassFirst's early grass call, so with
	// [Shaders.Grass.Main] DrawFirst off they are never drawn (the cards stay, a tester read it as "the new grass is gone"). Said in the
	// log whenever that state begins (the menu warns too, ImGuiManager.cpp's conflict rules).
	static bool saidNoDrawFirst = false;
	const bool noDrawFirst = S.Enabled && TheSettingManager->GetSettingI("Shaders.Grass.Main", "DrawFirst") == 0;
	if (noDrawFirst && !saidNoDrawFirst)
		Logger::Log("UNOFFICIAL GPU grass: on, but [Shaders.Grass.Main] DrawFirst is off: the strands are made from the grass drawn before the ground, so none are drawn (the game's grass cards as before) until DrawFirst is on again");
	saidNoDrawFirst = noDrawFirst;
}

bool BeginEarly(IDirect3DDevice9* Device, bool GrassEnabled) {
	Active = Armed = Replaced = false;
	HaveGlobals = false;
	Tufts.clear(); TuftDraw.clear(); Draws.clear();
	if (Off || !S.Enabled || !GrassEnabled || !Device) return false;
	if (!DxvkCompute::Available()) {
		static bool said = false;
		if (!said) Logger::Log("UNOFFICIAL GPU grass: needs the Vegas Shaders DXVK fork's d3d9.dll (1.7-grass); %s: the game's grass as before", DxvkCompute::Status());
		said = true;
		return false;
	}
	if (!TheShaderManager->GameState.isExterior) return false;
	LogCounts();
	if (!Ready()) return false;
	void** table = *(void***)Device;
	if (table[82] != (void*)&DrawHook) {
		DWORD old = 0;
		if (!VirtualProtect(&table[82], sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) return false;
		Next = (NewGrass::DrawIndexedPrimitiveFn)table[82];
		table[82] = (void*)&DrawHook;
		VirtualProtect(&table[82], sizeof(void*), old, &old);
		Hooked = true;
	}
	Active = table[82] == (void*)&DrawHook;
	return Active;
}

void Arm(void* Pass, int Part, float Nearest) {
	Armed = Replaced = false;
	if (!Active) return;
	if (Nearest > S.BladeDistance) { StatFar++; return; }
	ArmPass = Pass; ArmPart = Part; ArmNearest = (std::max)(Nearest, 0.0f);
	Armed = true;
}

void Disarm() { Armed = Replaced = false; ArmPass = nullptr; }

// UNOFFICIAL 2026-11-04 (terrain blending: GrassFirst's late replay, Render.cpp GrassListHook) whether the armed pass's card draw was taken,
// and whether its cards are kept anyway.
bool Took() { return Armed && Replaced; }
bool DiagEveryFrame() { return S.Enabled && S.Log >= 2 && DiagLines < 40000; }
bool StrandsFailed() { return CardsLost; }
bool KeepsCards() { return S.KeepCards; }
float FlashlightCasterReach() {
	const bool strands = !Off && S.Enabled && !S.KeepCards && Frames > 0 && NearCasterPipeline && FarCasterPipeline && TheShaderManager->GameState.isExterior;
	return strands ? S.BladeDistance : 0.0f;
}

// UNOFFICIAL 2026-11-04 the strands into the flashlight's shadow map, early in the frame (Render.cpp DrawGrassShadows, before the land):
// the light pass at the main list's end reads the map, and this frame's strands are only culled and drawn after it (terrain blending's
// late replay), so the strands are LAST frame's (their buffers and counts still hold them; only the sway lags a frame), moved into this
// frame's light: the map's matrix as drawn this frame, their eye's place against this frame's camera, the light against their eye.
// Depth-tested against the map's own depth (a standard projection cleared to 1: LESS_EQUAL, whatever the scene's depth), so a strand
// lands only where it is nearer the light than what the map holds.
void DrawFlashlightCasters(IDirect3DDevice9* Device) {
	if (FlashlightCasterReach() <= 0.0f || !Scene || !GrassShadows::Enabled || !Device) return;
	const UInt32 now = TheFrameRateManager->FrameNumber;
	if (LastBlockFrame != now && LastBlockFrame + 1 != now) return;	// this frame's (no terrain blending: drawn before the land) or the last (no stale strands)
	const GrassShaders* grass = TheShaderManager->Shaders.Grass;
	ShadowsExteriorEffect* shadowFx = TheShaderManager->Effects.ShadowsExteriors;
	if (!grass || grass->SpotShadow.x < 0.5f || !(grass->Spot[0].w > 0.0f) || !shadowFx || !shadowFx->Textures.ShadowSpotlightSurface[0] ||
		!shadowFx->Textures.ShadowCubeMapDepthSurface) return;
	ID3D9NvrExt* ext = DxvkCompute::Extension();
	if (!ext) return;

	FrameBlock fb = LastBlock;
	const D3DXVECTOR4& camera = TheRenderManager->CameraPosition;
	memcpy(fb.spotShadowRows, &TheShaderManager->SpotLightWorldToLightMatrix[0], sizeof(fb.spotShadowRows));
	fb.spotShadowShift[0] = (float)(LastEye[0] - camera.x); fb.spotShadowShift[1] = (float)(LastEye[1] - camera.y);
	fb.spotShadowShift[2] = (float)(LastEye[2] - camera.z); fb.spotShadowShift[3] = 1.0f;
	const D3DXVECTOR4& light = grass->Spot[0];	// camera-relative: against the strands' eye
	fb.spot[0][0] = (float)((double)light.x + camera.x - LastEye[0]); fb.spot[0][1] = (float)((double)light.y + camera.y - LastEye[1]);
	fb.spot[0][2] = (float)((double)light.z + camera.z - LastEye[2]); fb.spot[0][3] = light.w;
	if (FAILED(ext->UpdateBuffer(FrameBuf, 0, sizeof(fb), &fb))) return;

	D3DSURFACE_DESC mapDesc = {};
	shadowFx->Textures.ShadowSpotlightSurface[0]->GetDesc(&mapDesc);
	NVR_EXT_DEPTH_STENCIL mapDepth = {};
	mapDepth.pResource = shadowFx->Textures.ShadowCubeMapDepthSurface;
	mapDepth.DepthTest = TRUE;
	mapDepth.DepthWrite = TRUE;
	mapDepth.DepthCompare = NVR_EXT_COMPARE_LESS_EQUAL;
	const NVR_EXT_RESOURCE_BINDING casterRes[] = {
		{ SlotFrame,  NVR_EXT_BIND_UNIFORM_BUFFER, FrameBuf, 0, 0, 0, FALSE },
		{ SlotDraws,  NVR_EXT_BIND_STORAGE_BUFFER, DrawBuf, 0, 0, 0, FALSE },
		{ SlotBlades, NVR_EXT_BIND_STORAGE_BUFFER, BladeBuf, 0, 0, 0, FALSE },
	};
	for (int isFar = 0; isFar < 2; isFar++) {
		NVR_EXT_GEOMETRY_SCENE_DESC draw = {};
		draw.Geometry.Draw.pPipeline = isFar ? FarCasterPipeline : NearCasterPipeline;
		draw.Geometry.Draw.TargetCount = 1;
		draw.Geometry.Draw.Targets[0].pResource = shadowFx->Textures.ShadowSpotlightSurface[0];
		draw.Geometry.Draw.ViewportWidth = mapDesc.Width; draw.Geometry.Draw.ViewportHeight = mapDesc.Height;
		draw.Geometry.Draw.BindingCount = _countof(casterRes);
		draw.Geometry.Draw.pBindings = casterRes;
		draw.pDepthStencil = &mapDepth;
		draw.CullMode = NVR_EXT_CULL_NONE;
		draw.Multisample = FALSE;
		draw.pIndirectArgs = ArgsBuf;
		draw.IndirectOffset = isFar ? 16 : 0;
		if (FAILED(Scene->DrawGeometryScene(&draw))) {
			Logger::Log("UNOFFICIAL GPU grass: a flashlight shadow draw failed (DXVK's log says why): the strands cast no flashlight shadow from now on");
			NearCasterPipeline = FarCasterPipeline = nullptr;
			return;
		}
	}
	static unsigned drawn = 0;
	if (++drawn <= 3 || drawn % 3600 == 0) Logger::Log("UNOFFICIAL GPU grass: frame %u: last frame's strands drawn into the flashlight's shadow map", now);
}

void EndEarly(IDirect3DDevice9* Device) {
	CardsLost = false;
	Armed = Replaced = false;
	Unhook(Device);
	if (!Active) return;
	Active = false;
	Frames++;
	StrandFail = Tufts.empty() ? "nothing caught" : HaveGlobals ? nullptr : "no constants";
	if (!Tufts.empty() && HaveGlobals) {
		static GpuTimer timer("GPU grass (cull + draw)");
		GpuProfileScope gpu(timer, Device);
		CapturedNormals::BeforeForeignDraw(Device);	// UNOFFICIAL 2026-11-12 grass records: the strands' draws pass the capture's draw hook by; its targets go off first
		// UNOFFICIAL 2026-11-16 grass-cull: no strands drawn after the cards were skipped = those cards are drawn after all (Render.cpp
		// GrassFirst, StrandsFailed: the caught passes again, before the land)
		CardsLost = !RenderStrands(Device) && !S.KeepCards;
	}
	if (S.Log >= 2 && DiagLines < 40000) {	// UNOFFICIAL 2026-11-16 grass-cull: every frame (test only)
		DiagLines++;
		unsigned mixed = 0;
		for (const DrawRec& r : Draws) if (((unsigned)(r.scaleMask[3] + 0.5f) & 1u) != 0) mixed++;
		const D3DXVECTOR4& cam = TheRenderManager->CameraPosition;
		double eye[3] = {};
		const bool haveEye = HaveGlobals && EyeFromRows(&Globals[9], eye);
		Logger::Log("UNOFFICIAL GPU grass diag: frame %u: caught %u draws (%u mixed: part 1), %u tufts; left to the game %u (far %u, not card %u, normals %u, moved %u, full %u); swallowed %u; fade start %.1f; eye - camera %.1f %.1f %.1f; strands %s",
			TheFrameRateManager->FrameNumber, (unsigned)Draws.size(), mixed, (unsigned)Tufts.size(), StatLetThrough + StatFar, StatFar, StatNotCard, StatNormals, StatMoved, StatFull, StatSwallowed,
			HaveGlobals ? Globals[5][2] : 0.0f, haveEye ? eye[0] - cam.x : 0.0, haveEye ? eye[1] - cam.y : 0.0, haveEye ? eye[2] - cam.z : 0.0, StrandFail ? StrandFail : "drawn");
	}
	if (Frames <= 3 || Frames % 3600 == 0)
		Logger::Log("UNOFFICIAL GPU grass: frame %u: %u early grass draws caught (%u tufts, density %.2f), their cards %s; left to the game: %u (%u beyond BladeDistance, %u not a cut-out card, %u lit by real normals, %u not at the world origin / other transform, %u over the buffers); %u extra card draws swallowed",
			Frames, StatCaught, (unsigned)Tufts.size(), S.Density, S.KeepCards ? "kept (hybrid)" : "skipped", StatLetThrough + StatFar, StatFar, StatNotCard, StatNormals, StatMoved, StatFull, StatSwallowed);
	StatCaught = StatLetThrough = StatFar = StatNotCard = StatNormals = StatMoved = StatFull = StatSwallowed = 0;
}

}
