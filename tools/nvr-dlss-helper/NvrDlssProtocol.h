// NvrDlssProtocol.h -- the shared-memory block between New Vegas Reloaded (32-bit, inside the game) and NvrDlssHelper.exe
// (64-bit). MIT licence (tools/nvr-dlss-helper/LICENSE), so both sides may include it. No NVIDIA code or types in here.
//
// How a frame goes (docs/next/FORK2-DLSS.md has the long version):
//   NVR (render thread)                                      helper (its own process, same GPU, own Vulkan device)
//   CopyToShared colour/depth/motion (fork, GPU)
//   frames[N % NVR_DLSS_FRAME_RING] = this frame's values
//   latestFrame = N, SetEvent(frame event)          ----->   wakes up, reads frames[N % ring]
//   SignalShared(inputsReady, N)  (fork: flush)               records DLSS (or the pass-through copy) and submits it:
//   WaitShared(outputReady, N)    (GPU wait only)              GPU waits inputsReady >= N, signals outputReady = N
//   CopyFromShared output -> NVR's texture (GPU)
// Nobody waits on the CPU per frame. Fixed-size fields only (the two sides differ in pointer size); 8-byte alignment kept
// by hand so both compilers lay the block out the same way (static_asserts below).
//
// UNOFFICIAL 2026-10-30 protocol 2 (DLSS Ray Reconstruction, docs/next/FORK2-DLSS-RR.md): four more images (the RR guides), made only
// when NVR wants RR (features bit 0; imageCount 8, else 4); a frame with NVR_DLSS_FRAME_RR is evaluated by DLSS-D with the guides and
// the frame's matrices instead of DLSS SR; DLSS SR's preset per frame; the helper reports rrAvailable separately (no RR never ends SR).
//
// UNOFFICIAL 2026-11-01 protocol 3 (player report: with DLSS the first-person arms and gun ghost and smear while they animate): one more
// image, DLSS SR's "bias current colour" mask (NGX DLSS.Input.Bias.Current.Color.Mask), r16f at the inputs' size, render size in the
// top-left: 1 on the first-person weapon ([Shaders.TAA.DLSS] WeaponMask), FSR's reactive value elsewhere. It has its own descriptor
// (biasMask, after the image table), exists with NVR_DLSS_FEATURE_BIAS_MASK, and DLSS SR gets it on frames flagged NVR_DLSS_FRAME_BIAS_MASK.
// Protocol 2 helpers refuse a protocol 3 block (version and size): NVR then runs FSR 2, logged; the two ship together.

#pragma once

#include <stdint.h>

#define NVR_DLSS_MAGIC            0x53534C44u   // 'DLSS'
#define NVR_DLSS_PROTOCOL_VERSION 9u   // 2026-10-30 (2): RR; 2026-11-01 (3): bias mask; 2026-12-16 (4): Reflex 2 Frame Warp; 2026-12-18 (5): helper Raw Input mouse sink; 2026-12-26 (6): DLSS 4 FG; (7): 64-bit DXGI presenter; (8): 32-bit foreground-PID Vulkan G-SYNC presenter; (9): universal FG (DLSS-G + AMD FSR 3.1.4) + ring backpressure
#define NVR_DLSS_FRAME_RING       16u           // per-frame values kept; NVR never runs more than a few frames ahead
#define NVR_DLSS_FG_MAX_OUTPUTS   3u            // UNOFFICIAL 2026-12-26 protocol 6: up to 3 interpolated frames per real frame (2x / 3x / 4x MFG)
#define NVR_DLSS_FG_BUNDLE_SLOTS      5u        // UNOFFICIAL 2026-12-26 protocol 8: zero-copy VRAM bundle ring shared with 32-bit Vulkan G-SYNC presenter
#define NVR_DLSS_FG_MAX_BUNDLE_FRAMES 4u        // interp[0..2] + real

// File mapping and event names: <base> is passed to the helper as "--shm <base>"; the events are <base>-frame (auto-reset,
// NVR -> helper: a new frame) and <base>-status (auto-reset, helper -> NVR: state or message changed).
#define NVR_DLSS_EVENT_FRAME_SUFFIX  L"-frame"
#define NVR_DLSS_EVENT_STATUS_SUFFIX L"-status"

enum NvrDlssMode : uint32_t {
	NVR_DLSS_MODE_DLSS          = 0,   // NVIDIA DLSS (needs an RTX GPU and nvngx_dlss.dll next to the helper)
	NVR_DLSS_MODE_PASSTHROUGH   = 1,   // test: the colour input stretched to the output plus a frame marker (any NVIDIA GPU)
	NVR_DLSS_MODE_LATEWARP_ONLY = 2,   // UNOFFICIAL 2026-12-16 protocol 4: Reflex 2 Frame Warp alone when DLSS upscaling is off
	NVR_DLSS_MODE_FG_ONLY       = 3,   // UNOFFICIAL 2026-12-27 protocol 9: standalone AMD FSR 3.1.4 Frame Generation (any Vulkan 1.2 GPU)
};

// UNOFFICIAL 2026-12-27 protocol 9: Frame Generation backend selector ([Shaders.TAA.FrameGen] Backend).
enum NvrFgBackend : uint32_t {
	NVR_FG_BACKEND_AUTO  = 0,          // DLSS 4 FG (RTX 40/50) -> automatic fallback to AMD FSR 3.1.4 FG (RTX 30/20, GTX, AMD, Intel)
	NVR_FG_BACKEND_DLSSG = 1,          // Force NVIDIA DLSS 4 FG (RTX 40/50 only)
	NVR_FG_BACKEND_FSR31 = 2,          // Force AMD FidelityFX FSR 3.1.4 FG (2x, any Vulkan 1.2 GPU)
};

// NvrDlssShared::fgCapabilities bitmask (low byte = available backends, byte 1 = active backend)
#define NVR_FG_CAP_DLSSG 1u
#define NVR_FG_CAP_FSR31 2u

enum NvrDlssState : uint32_t {
	NVR_DLSS_STATE_STARTING = 0,
	NVR_DLSS_STATE_READY    = 1,     // images and semaphores imported; frames are taken
	NVR_DLSS_STATE_FAILED   = 2,     // see message; the helper exits
	NVR_DLSS_STATE_EXITED   = 3,
};

enum NvrDlssImage : uint32_t {
	NVR_DLSS_IMAGE_COLOR  = 0,       // render size in the top-left of an input-size image (RR frames: linear HDR)
	NVR_DLSS_IMAGE_DEPTH  = 1,       // r: device depth 0 near .. 1 far (not inverted)
	NVR_DLSS_IMAGE_MOTION = 2,       // rg: previous uv - current uv, render size, unjittered
	NVR_DLSS_IMAGE_OUTPUT = 3,       // display size, written whole by the helper every frame
	// UNOFFICIAL 2026-10-30 protocol 2: the RR guides (input size, render size in the top-left), only with NVR_DLSS_FEATURE_RR
	NVR_DLSS_IMAGE_DIFFUSE_ALBEDO  = 4,   // rgba16f: rgb diffuse albedo
	NVR_DLSS_IMAGE_SPECULAR_ALBEDO = 5,   // rgba16f: rgb specular albedo (integrated reflectance)
	NVR_DLSS_IMAGE_NORMALS         = 6,   // rgba16f: xyz unit normal (camera-relative world space, view space with NVR_DLSS_RR_NORMALS_VIEW)
	NVR_DLSS_IMAGE_ROUGHNESS       = 7,   // r16f: linear roughness
	NVR_DLSS_IMAGE_COUNT_SR = 4,     // the images of a helper start without RR (imageCount)
	NVR_DLSS_IMAGE_COUNT  = 8,       // the table's size; imageCount says how many were made (4 or 8). Inputs: every index but OUTPUT
	// UNOFFICIAL 2026-11-01 protocol 3: not in the table (NvrDlssShared::biasMask), only with NVR_DLSS_FEATURE_BIAS_MASK
	NVR_DLSS_IMAGE_BIAS_MASK = 8,    // r16f: DLSS SR's bias current colour mask [0, 1] (1 = trust this frame's colour: the weapon)
};

// NvrDlssShared::features (NVR, setup)
#define NVR_DLSS_FEATURE_RR          1u  // the RR images exist and NVR may send RR frames: the helper checks RR at start
#define NVR_DLSS_FEATURE_BIAS_MASK   2u  // UNOFFICIAL 2026-11-01 protocol 3: NvrDlssShared::biasMask exists
#define NVR_DLSS_FEATURE_LATEWARP    4u  // UNOFFICIAL 2026-12-16 protocol 4: latewarpColor/Output/Mask exist; helper checks NGX feature 15
#define NVR_DLSS_FEATURE_FG          8u  // UNOFFICIAL 2026-12-26 protocol 6: fgBackbuffer/fgHudless/fgOutputs exist; helper checks NGX DLSS-G
// NvrDlssFrame::flags (NVR, per frame)
#define NVR_DLSS_FRAME_RR            1u  // evaluate DLSS-D (Ray Reconstruction) with the guides and the matrices, not DLSS SR
#define NVR_DLSS_FRAME_BIAS_MASK     2u  // UNOFFICIAL 2026-11-01 protocol 3: this frame's bias mask is written: DLSS SR gets it (else no mask)
#define NVR_DLSS_FRAME_LATEWARP      4u  // UNOFFICIAL 2026-12-16 protocol 4: evaluate Reflex 2 Frame Warp (worldToView=M, viewToClip=invM)
#define NVR_DLSS_FRAME_LATEWARP_MASK 8u  // UNOFFICIAL 2026-12-16 protocol 4: latewarpMask is valid this frame (1st-person NoWarpMask)
#define NVR_DLSS_FRAME_FG            16u // UNOFFICIAL 2026-12-26 protocol 6: evaluate DLSS-G Frame Generation using fgParams[frame % ring]
#define NVR_DLSS_FRAME_FG_HUDLESS    32u // UNOFFICIAL 2026-12-26 protocol 6: fgHudless holds valid pre-HUD scene color this frame
#define NVR_DLSS_FRAME_FG_PRESENT    64u // UNOFFICIAL 2026-12-26 protocol 7: hand generated+real bundle to helper's 64-bit Vulkan swapchain presenter
// NvrDlssFrame::rrOptions (NVR, per frame; unverified NGX conventions a tester can flip, docs/next/FORK2-DLSS-RR.md)
#define NVR_DLSS_RR_NORMALS_VIEW  1u     // the normals are in view space (else camera-relative world space)
#define NVR_DLSS_RR_DEPTH_LINEAR  2u     // tell DLSS-D the depth is not hardware depth (DLSS.Use.HW.Depth 0; else 1)

// NvrDlssFrame::preset: DLSS SR's model, NVR's own numbers ([Shaders.TAA.DLSS] Preset); the helper maps them to NGX's preset
// letters per quality mode and re-creates the feature when it changes.
enum NvrDlssPreset : uint32_t {
	NVR_DLSS_PRESET_DEFAULT       = 0,   // no hint: the DLL's own choice (310.9.16: transformer K / M / L)
	NVR_DLSS_PRESET_CNN           = 1,   // E; F at DLAA and Ultra Performance (NVIDIA's last CNN defaults)
	NVR_DLSS_PRESET_TRANSFORMER   = 2,   // K at DLAA / Quality / Balanced, M at Performance, L at Ultra Performance
	NVR_DLSS_PRESET_TRANSFORMER_J = 3,   // J everywhere
	NVR_DLSS_PRESET_COUNT         = 4,
};
// NvrDlssFrame::rrPreset ([Shaders.TAA.DLSS] RRPreset)
// UNOFFICIAL 2026-11-15 (docs/next/DLSS-RR-MODEL.md): F (NVIDIA's second-generation RR transformer, "DLSS 4.5 Ray Reconstruction",
// already inside the nvngx_dlssd.dll 310.9.16 that ships; needs driver 580.00 or newer) and AUTO (the helper picks F on RTX 40 / 50
// class GPUs and E on RTX 20 / 30). No protocol change: a helper from before reads 3 and 4 as out of range, i.e. as DEFAULT (no hint).
enum NvrDlssRrPreset : uint32_t {
	NVR_DLSS_RR_PRESET_DEFAULT = 0,      // no hint
	NVR_DLSS_RR_PRESET_D       = 1,      // NGX's RR preset D (4)
	NVR_DLSS_RR_PRESET_E       = 2,      // NGX's RR preset E (5): the first-generation transformer, "the current model"
	NVR_DLSS_RR_PRESET_F       = 3,      // NGX's RR preset F (6): the second-generation transformer, "the newer model"
	NVR_DLSS_RR_PRESET_AUTO    = 4,      // the helper decides by GPU generation and driver: F or E (its log says which and why)
	NVR_DLSS_RR_PRESET_COUNT   = 5,
};

// What the fork's ID3D9NvrExtSharedImage::GetInfo reported, plus the NT handle duplicated into the helper's process.
struct NvrDlssImageDesc {
	uint64_t	handle;              // HANDLE value valid in the helper's process (the helper closes it after importing)
	uint64_t	allocationSize;
	uint32_t	memoryTypeIndex;
	uint32_t	vkFormat;
	uint32_t	width, height;
	uint32_t	usage;
	uint32_t	flags;
	uint32_t	tiling;
	uint32_t	layout;              // the layout the image is in between uses (GENERAL)
	uint32_t	handleType;
	uint32_t	dedicated;
};

struct NvrDlssFrame {
	uint64_t	frame;               // N: the helper waits for inputsReady >= N and signals outputReady = N
	int64_t		writtenQpc;          // QueryPerformanceCounter when NVR wrote this (the same clock in both processes)
	uint32_t	renderWidth, renderHeight;
	uint32_t	reset;               // no usable history
	uint32_t	hdr;                 // colour is linear HDR (before tonemapping)
	float		jitterX, jitterY;    // sub-pixel offset in render pixels, DLSS's convention (NVR converts)
	float		mvScaleX, mvScaleY;  // motion texel * scale = render pixels
	float		preExposure;         // 1
	float		frameTimeMs;
	uint32_t	quality;             // NVSDK_NGX_PerfQuality_Value number (NVR picks it from render / display size)
	uint32_t	flags;               // NVR_DLSS_FRAME_* (protocol 2)
	// ---- protocol 2 (2026-10-30)
	uint32_t	preset;              // NvrDlssPreset (DLSS SR)
	uint32_t	rrPreset;            // NvrDlssRrPreset (RR frames)
	uint32_t	rrOptions;           // NVR_DLSS_RR_* (RR frames)
	uint32_t	pad;
	float		worldToView[16];     // RR frames: camera-relative view (rotation only), D3DX row-vector layout (row-major, v * M)
	float		viewToClip[16];      // RR frames: the unjittered projection, the same layout
};

// UNOFFICIAL 2026-12-26 protocol 6: per-frame DLSS-G Frame Generation parameters (indexed by frame % NVR_DLSS_FRAME_RING).
struct NvrDlssFgParams {
	uint32_t	multiFrameCount;     // 1 = 2x, 2 = 3x, 3 = 4x (clamped to min(fgMultiFrameMax, NVR_DLSS_FG_MAX_OUTPUTS))
	uint32_t	reset;               // 1 = camera cut / menu resume / first frame (no usable history)
	uint32_t	depthInverted;       // 0 = standard hardware depth (0 near..1 far), 1 = reversed
	uint32_t	colorBuffersHdr;     // 0 = SDR/tonemapped, 1 = linear HDR
	uint32_t	mvecWidth;           // active render width inside images[DEPTH] and images[MOTION]
	uint32_t	mvecHeight;          // active render height inside images[DEPTH] and images[MOTION]
	uint32_t	menuDetection;       // 1 = let DLSS-G detect fullscreen menus automatically
	uint32_t	fgBackend;           // NvrFgBackend (0=Auto, 1=DLSS-G, 2=FSR 3.1.4)
	uint64_t	backbufferFrameId;   // monotonic counter per real presented frame (required by DLSS-G)
	float		cameraPos[3];
	float		cameraNear;
	float		cameraRight[3];
	float		cameraFar;
	float		cameraUp[3];
	float		cameraFov;           // vertical FOV in radians
	float		cameraFwd[3];
	float		cameraAspect;
	float		mvecScaleX;          // pixel-unit scale factors (mvecWidth, mvecHeight when MOTION stores normalized prevUV - curUV)
	float		mvecScaleY;
	float		jitterX;             // clip-space jitter offset (or 0 when MVs unjittered)
	float		jitterY;
	float		cameraViewToClip[16];
	float		clipToCameraView[16];
	float		clipToPrevClip[16];
	float		prevClipToClip[16];
};

// UNOFFICIAL 2026-12-26 protocol 8: per-slot metadata for the 32-bit foreground-PID Vulkan G-SYNC presenter.
struct NvrDlssFgBundleSlot {
	uint64_t	seq;                 // monotonic bundle sequence (written last with release barrier; 0 = being overwritten)
	uint64_t	gpuDoneValue;        // timeline value on fgVkBundleSem marking this bundle GPU-ready
	int64_t		arrivalQpc;          // QPC timestamp when bundle was published
	uint32_t	frameCount;          // 1..4 (interp[0..N-1] + real)
	uint32_t	disabled;            // 1 if DLSS-G flagged menu/cut on this frame
};

struct NvrDlssShared {
	// ---- written by NVR before it starts the helper, read-only afterwards
	uint32_t	magic;
	uint32_t	version;
	uint32_t	size;                // sizeof(NvrDlssShared)
	uint32_t	mode;                // NvrDlssMode
	uint32_t	parentPid;
	uint32_t	vendorId;            // of DXVK's Vulkan device
	uint8_t		deviceLuid[8];
	uint32_t	deviceLuidValid;
	uint32_t	imageCount;          // images made: NVR_DLSS_IMAGE_COUNT_SR, or NVR_DLSS_IMAGE_COUNT with NVR_DLSS_FEATURE_RR (protocol 2)
	uint8_t		deviceUuid[16];
	uint8_t		driverUuid[16];
	NvrDlssImageDesc images[NVR_DLSS_IMAGE_COUNT];
	NvrDlssImageDesc biasMask;       // UNOFFICIAL 2026-11-01 protocol 3: NVR_DLSS_IMAGE_BIAS_MASK, with NVR_DLSS_FEATURE_BIAS_MASK
	NvrDlssImageDesc latewarpColor;  // UNOFFICIAL 2026-12-16 protocol 4: display-size hudless color input (NVR_DLSS_FEATURE_LATEWARP)
	NvrDlssImageDesc latewarpOutput; // UNOFFICIAL 2026-12-16 protocol 4: display-size warped output
	NvrDlssImageDesc latewarpMask;   // UNOFFICIAL 2026-12-16 protocol 4: display-size NoWarpMask (r > 0 = do not warp, 1st-person rig)
	NvrDlssImageDesc fgBackbuffer;   // UNOFFICIAL 2026-12-26 protocol 6: display-size post-HUD backbuffer input (NVR_DLSS_FEATURE_FG)
	NvrDlssImageDesc fgHudless;      // UNOFFICIAL 2026-12-26 protocol 6: display-size pre-HUD scene color input (NVR_DLSS_FEATURE_FG)
	NvrDlssImageDesc fgOutputs[NVR_DLSS_FG_MAX_OUTPUTS]; // UNOFFICIAL 2026-12-26 protocol 6: interpolated output frames [0..multiFrameCount-1]
	uint64_t	semInputsReady;      // HANDLE values valid in the helper's process (timeline semaphores, OPAQUE_WIN32)
	uint64_t	semOutputReady;
	uint32_t	displayWidth, displayHeight;
	uint32_t	inputWidth, inputHeight;
	uint32_t	setupDone;           // 1 once everything above is filled in
	uint32_t	features;            // NVR_DLSS_FEATURE_* (protocol 2)

	// ---- per frame, written by NVR (latestFrame last, with a release barrier)
	volatile int64_t	latestFrame;
	NvrDlssFrame		frames[NVR_DLSS_FRAME_RING];
	NvrDlssFgParams		fgParams[NVR_DLSS_FRAME_RING]; // UNOFFICIAL 2026-12-26 protocol 6: DLSS-G per-frame metadata

	// ---- written by the helper
	volatile uint32_t	state;               // NvrDlssState
	volatile uint32_t	ngxAvailable;        // 1: DLSS can run on this GPU (0 also when built without NVIDIA's SDK)
	volatile int32_t	ngxResult;           // the last NGX result code (0 = none)
	volatile uint32_t	messageSerial;       // incremented with every new message
	volatile int64_t	submittedFrame;      // the last frame the helper submitted
	volatile uint64_t	framesSubmitted;
	volatile uint32_t	gpuTimeUsLast;       // the helper's own GPU work per frame (timestamps), microseconds
	volatile uint32_t	gpuTimeUsAvg;        // average of the last 64
	volatile uint32_t	responseUsAvg;       // NVR's write -> the helper's submit, CPU, average of the last 64
	volatile uint32_t	responseUsMax;       // worst since the last report
	volatile uint32_t	paramMismatches;     // frames whose values were overwritten before the helper read them
	volatile uint32_t	dlssEvaluated;       // frames DLSS itself ran (0 in pass-through)
	// ---- protocol 2 (2026-10-30), written by the helper
	volatile uint32_t	rrAvailable;         // 1: RR frames are evaluated (DLSS-D, or the pass-through test); 0: NVR sends none (SR goes on)
	volatile uint32_t	rrEvaluated;         // RR frames the helper evaluated (pass-through ones included)
	volatile int32_t	rrResult;            // the last DLSS-D NGX result code (0 = none)
	volatile uint32_t	biasMaskFrames;      // UNOFFICIAL 2026-11-01 protocol 3: frames whose bias mask the helper used (pass-through: imported and copied)
	// ---- protocol 4 (2026-12-16), written by the helper
	volatile uint32_t	latewarpAvailable;   // 1: Reflex 2 Frame Warp (NGX feature 15) ready on this GPU; 0: unavailable
	volatile uint32_t	latewarpEvaluated;   // Frame Warp frames evaluated by the helper
	volatile int32_t	latewarpResult;      // last Latewarp NGX result code (0 = none)
	// ---- protocol 5 (2026-12-18), written by the helper (out-of-process Raw Input mouse sink + separate Latewarp GPU timing)
	volatile uint32_t	rawMouseActive;      // 1: helper's separate-process RIDEV_INPUTSINK mouse listener is active (zero DirectInput conflict)
	volatile int64_t	rawMouseX;           // monotonic raw hardware mouse X counts accumulated in helper process
	volatile int64_t	rawMouseY;           // monotonic raw hardware mouse Y counts accumulated in helper process
	volatile uint32_t	latewarpGpuUsLast;   // Frame Warp GPU pass time (separate from DLSS gpuTimeUsLast), microseconds
	volatile uint32_t	latewarpGpuUsAvg;    // average of the last 64 Frame Warp passes
	// ---- protocol 6 (2026-12-26), written by the helper (DLSS 4 Frame Generation / Multi-Frame Gen)
	volatile uint32_t	fgAvailable;         // 1: DLSS-G Frame Generation ready on this GPU; 0: unavailable
	volatile uint32_t	fgMultiFrameMax;     // max interpolated frames supported (1 = 2x, 2 = 3x, 3+ = 4x+ MFG)
	volatile uint32_t	fgEvaluated;         // DLSS-G frames evaluated by the helper
	volatile int32_t	fgResult;            // last DLSS-G NGX result code (0 = none)
	volatile uint32_t	fgGpuUsLast;         // DLSS-G GPU pass time, microseconds
	volatile uint32_t	fgGpuUsAvg;          // average of the last 64 DLSS-G passes
	volatile uint32_t	fgLastDisabled;      // 1: DLSS-G's OutputDisableInterpolation flagged menu/cut on the last completed FG frame
	volatile uint32_t	fgConsumedSeqLo;     // presenter -> NVR: low 32 bits of last bundle seq claimed for scanout (ring backpressure; 0 = none)
	volatile uint32_t	fgCapabilities;      // protocol 9: NVR_FG_CAP_DLSSG | NVR_FG_CAP_FSR31 | ((activeBackend & 0xFF) << 8)
	volatile uint32_t	fgBundleFrameCount;  // P7-09: active frames per bundle slot (2..NVR_DLSS_FG_MAX_BUNDLE_FRAMES; 0 = legacy 4)
	// ---- protocol 7 (2026-12-26): 64-bit independent DXGI 1.5 flip-metering presenter
	volatile uint64_t	fgTargetHwnd;        // NVR -> helper: FalloutNV game window HWND (zero-extended)
	volatile uint64_t	fgHostHwnd;          // NVR -> helper: FalloutNV-owned foreground-PID overlay HWND for pm=2 G-SYNC (0 = helper creates its own)
	volatile uint32_t	fgOverlayActive;     // NVR -> helper: 1 = show & pace overlay over game; 0 = hide (menus/Alt-Tab/FG off)
	volatile uint32_t	fgOverlayMode;       // NVR -> helper: 1 = 64-bit Vulkan swapchain overlay; 0 = legacy D3D9 main-thread present
	volatile uint32_t	fgPresentMode;       // NVR -> helper: 0 = Mailbox (tear-free paced), 1 = FIFO VSync, 2 = Immediate
	volatile uint32_t	fgOverlayReady;      // helper -> NVR: 1 = 64-bit Vulkan swapchain presenter active
	volatile uint32_t	fgPresentedFpsX10;   // helper -> NVR: true scanout FPS * 10 measured on presenter thread
	volatile uint32_t	fgPresentP99Us;      // helper -> NVR: 99th-percentile scanout interval in microseconds
	// ---- protocol 8 (2026-12-26): 32-bit foreground-PID Vulkan G-SYNC presenter (reuses DXVK's VkDevice, 0 MB extra driver VA)
	NvrDlssImageDesc	fgVkBundleImgs[NVR_DLSS_FG_BUNDLE_SLOTS][NVR_DLSS_FG_MAX_BUNDLE_FRAMES]; // D3D11_TEXTURE_BIT NT handles duplicated into parentPid
	NvrDlssFgBundleSlot	fgVkSlots[NVR_DLSS_FG_BUNDLE_SLOTS];
	volatile uint64_t	fgVkBundleSem;       // OPAQUE_WIN32 timeline semaphore handle duplicated into parentPid (signaled with outputReady)
	volatile uint32_t	fgVkReady;           // helper -> NVR: 1 once fgVkBundleImgs + fgVkBundleSem are exported
	volatile int32_t	fgVkActiveSlot;      // NVR -> helper: slot currently being scanned out by 32-bit Vk presenter (-1 = none)
	volatile uint32_t	fgVkEmaRealUs;       // helper -> NVR: EMA real frame period in microseconds
	volatile uint32_t	fgVkPresenterActive; // NVR -> helper: 1 = 32-bit Vulkan G-SYNC presenter owns pm=2 (64-bit helper steps aside)
	char				message[512];        // the last status line, NUL-terminated (the helper's log has them all)

	// ---- written by NVR
	volatile uint32_t	quit;                // 1: exit
	uint32_t			pad2;
};

#ifdef __cplusplus
static_assert(sizeof(NvrDlssImageDesc) == 56, "NvrDlssImageDesc layout");
static_assert(sizeof(NvrDlssFrame) == 208, "NvrDlssFrame layout");
static_assert(sizeof(NvrDlssFgParams) == 376, "NvrDlssFgParams layout");
static_assert(sizeof(NvrDlssFgBundleSlot) == 32, "NvrDlssFgBundleSlot layout");
static_assert(sizeof(NvrDlssShared) == 12432, "NvrDlssShared layout (the same in the 32-bit and the 64-bit build)");
#endif
