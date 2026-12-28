#pragma once

// UNOFFICIAL 2026-10-28 (NVR DXVK): the ray tracing core shared by NVR's RT effects (docs\next\FORK-RT-CORE.md).
//
// Windows' 32-bit Vulkan drivers offer no ray tracing, so the scene lives in a 64-bit helper, NvrRtHelper.exe (tools\nvr-rt-helper),
// on the same GPU. Every frame, at one point of the frame (RtCore::Frame, after the depth and normals exist, before the sun shadows),
// the core:
//   1. gathers the scene: the opaque static geometry of the loaded cells within [Main.Main.RayTracing] SceneRadius of the camera
//      (land and objects; not actors, alpha-tested or blended geometry, SpeedTree leaves, decals): each new geometry is converted
//      by the fork (ID3D9NvrExtRt::StageGeometry) into the shared arena image and built ONCE in the helper; each frame only the
//      instance list (camera-relative transforms) goes over;
//   2. asks every RT effect (a User) that wants to trace this frame to record: CopyIn its inputs into shared images, AddPass its
//      trace passes (compute shaders run by the helper), CopyOut its results into NVR textures;
//   3. records, in DXVK's command stream: the arena copy, the inputs, "inputs ready" = N, a GPU wait for "output ready" = N, the
//      outputs. Nothing waits on the CPU.
// Off (no user wants RT), native D3D9, stock DXVK, a fork without patch 0028, a GPU without ray tracing for 64-bit programs, or no
// helper: nothing runs and the users keep their old paths (the reason is logged once). A helper that dies or stops answering is
// ended by a watchdog thread, which releases the GPU wait; RT is then off for the session.
//
// Coordinates: scene space = world space minus the camera position (TheRenderManager->CameraPosition), Gamebryo units, z up;
// RenderManager::CreateD3DMatrix's convention. A trace pass gets what it needs to reconstruct positions in its own constants.

#include "NvrDxvkExt.h"

struct NvrRtShared;

class RtCore {
public:
	struct User {
		const char*	Name;
		bool		(*Wants)();							// it traces this frame
		void		(*Setup)();							// registers its images (AddImage) before each helper start
		void		(*Record)(IDirect3DDevice9* Device);	// this frame's CopyIn / AddPass / CopyOut
		UINT		Point = 0;							// (2026-10-28 RT reflections) 0: recorded in Frame; 1: only through Exchange
		UINT		Order = 0;							// (2026-11-05) Setup order at a helper start, low first: a user whose images do not fit
												// the protocol's NVR_RT_MAX_IMAGES is left out for the session (the others keep tracing)
		// UNOFFICIAL 2026-11-11 (PT early kick, docs/next/PT-EARLY-KICK-BUDGET-2026-11-11.md Q1) a Point-0 user whose Record reads nothing
		// of this frame's draws: SubmitEarly records it too (same record, same collect), so it costs no second exchange at Frame
		bool		RidesEarly = false;
	};

	static void			AddUser(const User& user);
	// Optional: the cull mask of each instance (default 0x01 land, 0x02 objects); one hook, the last set wins. 0 = never hit.
	static void			SetMaskHook(UInt32 (*Hook)(NiGeometry* Geometry, bool Land));

	// Setup only: a shared image (a pass's input or output); returns its index (or -1). Index 0 is the core's arena. The image is made
	// with both sides rounded up to 256 texels (the game's and the helper's drivers agree on the layout only then): the content is the
	// top-left Width x Height; give the logical size to the pass in its constants. CopyOut copies only that rectangle.
	static int			AddImage(const char* Name, UINT Width, UINT Height, NVR_EXT_SHARED_FORMAT Format);
	// (2026-11-07, protocol 6) in Setup: this many megabytes of the helper's scratch store (binding 20: zero at start, kept between frames,
	// never shared with the game) are needed; the helper makes the largest any user asked for
	static void			AskScratch(UINT Megabytes);
	// A trace shader, Data\Shaders\VegasShaders\Compute\Rt\<Name>.spv (the helper compiles it once); any time; -1 if full.
	static int			AddShader(const char* Name);

	// Record only:
	static bool			CopyIn(int Image, IUnknown* Source, const RECT* Rect = nullptr);
	// UNOFFICIAL 2026-11-19: explicit active RenderRect sub-rect copy into a shared image (CopyIn with null Rect also auto-crops when
	// RenderRect::Active() and Source + Image match screen or half-screen dimensions; atlases, sky panoramas and tables are never cropped).
	static bool			CopyInActiveRect(int Image, IDirect3DBaseTexture9* Source);
	static bool			CopyInActiveRect(int Image, IDirect3DSurface9* Source);
	// Up to 12 images (2026-10-30): Images[0..7] at bindings 2..9, Images[8..11] at 12..15 (records 10, geometry 11 unchanged;
	// a helper older than 2026-10-30 skips a pass with more than 8)
	static bool			AddPass(int Shader, const int* Images, UINT ImageCount, UINT WriteMask, const void* Constants, UINT ConstantsSize,
							UINT GroupsX, UINT GroupsY);
	// UNOFFICIAL 2026-11-07 (ShadowDenoiser): passes this frame record still has room for (NVR_RT_MAX_PASSES a frame), so a user that
	// needs two passes in a row (a trace and its denoiser) can take its one-pass path instead of losing the second
	static UINT			PassesLeft();
	static bool			CopyOut(int Image, IUnknown* Target);
	static bool			CopyOut(int Image, IUnknown* Target, UINT Width, UINT Height);	// only the top-left Width x Height (a pass that wrote less)

	static void			Frame(IDirect3DDevice9* Device);	// the RT point of the frame
	// UNOFFICIAL 2026-10-28 (RT reflections) a second exchange of the frame, for one Point-1 user, where that user calls it (Reflections:
	// between its ray generation and its resolve pass, in the post chain). It records only that user's Record as its own frame record
	// (its own semaphore values: the record counter counts exchanges), with this frame's scene: the instance list Frame gathered, or a
	// gather of its own when Frame did not exchange this frame. A second GPU bubble, only while such a user is on. True: the user's
	// outputs are recorded (ready for any pass recorded after this call).
	static bool			Exchange(IDirect3DDevice9* Device, const User& user);
#define NVR_RTCORE_EXCHANGE 1
	// UNOFFICIAL 2026-11-07 (SameFrame lamp shadows, docs/next/FORK-RT-LAMPS.md) the frame's FIRST exchange, before the world draw, for
	// one user, where that user calls it (RtLampShadows: right after TAA's jitter, before the world's first draw). It does Frame's start
	// checks itself (starts / polls the helper, the screen size) and gathers the frame's scene: the frame's later exchanges (Frame's
	// Point-0 users, a Point-1 user) reuse it. Outdoors with [Main.Main.RayTracing] Grass on it refuses (false): the grass is noted by
	// the world's own draws, which have not run yet; the user then traces at Frame as before. True: the user's outputs are recorded
	// (ready for the world's draws).
	static bool			ExchangeEarly(IDirect3DDevice9* Device, const User& user);
	// UNOFFICIAL 2026-11-10 (PT early kick, bench only; docs/next/PT-EARLY-KICK-PLAN-2026-11-10.md) split exchange for one user: SubmitEarly at
	// the world's start (after RtLampShadows::TraceBeforeWorld) gathers the scene (or reuses this frame's), runs the user's Record and signals
	// the helper without waiting; CollectEarly waits for that frame and runs its CopyOuts. One frame in flight: any later exchange, Frame and
	// SubmitEarly collect an open one first; a helper stop drops it. Outdoors with Grass on it does not refuse (unlike ExchangeEarly): that
	// frame's scene has no grass. The user's Record sees last frame's lamp list and must take no G-buffer input.
	static bool			EarlyPtWanted();									// env NVR_RT_EARLY_PT set (read once)
	static bool			SubmitEarly(IDirect3DDevice9* Device, const User* user);	// true: signalled for this user alone and pending
	static bool			EarlyPending();									// a Submit is open
	static bool			RecordingEarly();								// true while SubmitEarly is recording passes (before world/CombineDepth)
	static void			CollectEarly(IDirect3DDevice9* Device);			// waits for the pending frame + its copies; no-op when nothing is pending
	// this user's Record went with this game frame's SubmitEarly (true from the submit to the frame's end, also after the collect):
	// RtCore::Frame does not record it again
	static bool			SubmittedEarlyThisFrame(const User* user);
	// UNOFFICIAL 2026-11-16 (fd-batchH, docs/next/FD-BATCH-H.md) [Main.Main.RayTracing] OverlapExchange (0 off, the default; 1 collect at the
	// next frame's RT point; 2 collect at the next frame's start; 3 motion-capable overlap up to 5.0 deg/frame turn): Frame's exchange signals the
	// helper without the game's GPU waiting for it; it is collected (the wait + the copies out) before the next exchange records anything. True
	// from Frame until that collect when this frame's exchange was left open: the Point-0 users' targets then hold the PREVIOUS exchange's results
	// (traced with the camera, jitter and constants their previous Record used). Modes 1-2 overlap while the camera is still (< 0.1 deg, < 2 units);
	// mode 3 stays overlapped up to 5.0 deg/frame and falls back to synchronous wait on first frame, cell/scale change, camera cut, or > 5.0 deg whip-pan.
	static bool			OutputsLate();
	// UNOFFICIAL 2026-11-19: while OutputsLate() is true, fills the camera state (view, projection, world camera position) that the Point-0
	// trace currently sitting in the output targets was rendered with, and returns true (false otherwise).
	static bool			LateCamera(D3DXMATRIX& outView, D3DXMATRIX& outProj, D3DXVECTOR4& outCamPos);
	// The eye in scene space. The scene is world minus TheRenderManager->CameraPosition, the NiCamera's world translation (the eye), so
	// this is (0, 0, 0). Use it for every ray origin from the camera: Pointers::Generic::CameraLocation is NOT the eye (it read ~0
	// in the game while the eye was 71000 units away: every ray started outside the scene, FORK-RT-SUN.md rtsun-4).
	static D3DXVECTOR3	Eye();
	static bool			Running();							// the helper is ready (users trace from the frame after it got ready)
	// UNOFFICIAL 2026-11-15 (RT master switches, docs/next/RT-MASTER-SWITCHES.md) [Main.Main.RayTracing] RTInteriors / RTExteriors (live, both
	// true by default; a missing key counts as true). Gated(): the switch for the space the player is in (GameState.isExterior: an interior cell
	// with a sky or without a worldspace is an interior) is off. While gated the core behaves as if the helper were not running: Running(),
	// the atlas / actors / grass / decals questions and Exchange say no, Frame / ExchangeEarly / SubmitEarly exchange nothing, every RT effect
	// takes the path it takes without a helper (its raster twin), and the idle clock (IdleStopMinutes) runs. The effects' settings are not touched.
	static bool			Gated();
	// ShaderManager::UpdateConstants, once a frame, after the cell and isCameraCut are known: reads the two switches and sets Gated() for the
	// frame. True when the gate changed this frame while the helper was up (ShaderManager then makes the frame a camera cut, so every history,
	// raster and traced, starts over instead of blending what it kept from before the change).
	static bool			UpdateGate(bool Exterior);
	// UNOFFICIAL 2026-11-07 (ptaaa-fog) another user than Name (not left out) wants to trace this frame. A user that only rides along with
	// the RT effects the player switched on (RT fog visibility: on by default) asks this in its Wants, with Running(), so it never starts the
	// helper or keeps it tracing by itself.
	static bool			OthersWant(const char* Name);
	static bool			LeftOut(const char* Name);			// (2026-11-05) this user's images did not fit at the helper start: it does not trace
	// UNOFFICIAL 2026-11-02 (bench warm slot, shot command reloadshaders): stop a running helper; it starts again on the next frame an RT
	// effect wants it, so it loads every Compute\Rt\*.spv again (and settings read at its start: HitTextures ...). Users' Setup runs again.
	static void			Restart(const char* Why);
	// UNOFFICIAL 2026-11-07 (rt-shutdown) the game is exiting (xNVSE ExitGame / ExitGame_Console, the window closing): the helper finishes
	// every recorded frame, DXVK's queue is drained, the helper exits (Core::Stop's order; ~5 s at most); RT stays off from then on.
	// Render (main) thread only, outside a frame's recording; any number of calls.
	static void			Shutdown(const char* Why);
	static const char*	StatusText();
	static const NvrRtShared* Helper();						// the helper's counters (null when not running)
	static UInt32		Instances();						// this frame's
	static UInt32		Geometries();						// known (built or waiting for arena space)
	static UInt32		Waiting();							// geometries not yet sent (the arena was full this frame)
	static UInt32		Released();							// geometries released since start
	// UNOFFICIAL 2026-10-29 alpha-tested casters ([Main.Main.RayTracing] AlphaTested, read at each helper start): true while the scene
	// holds them (instance mask NVR_RT_MASK_ALPHA = 0x10, non-opaque: rays that do not test alpha must leave 0x10 out of their cull
	// mask). A pass that tests them adds AlphaAtlasImage() to its images and includes Compute\Rt\RtAlpha.glsl (FORK-RT-CORE.md).
	static bool			AlphaTested();
	static int			AlphaAtlasImage();					// the alpha atlas' image index (-1: none)
	// UNOFFICIAL 2026-11-07 (rtgap-decals) decals ([Main.Main.RayTracing] Decals, live, with AlphaTested): true while the scene may hold them
	// (alpha-tested, mask 0x10, custom index NVR_RT_CUSTOM_DECAL). A pass whose rays treat the cut-outs as solid (gl_RayFlagsOpaqueEXT over
	// mask 0x10) would see them as solid quads: such a pass must test candidates instead (RtAlpha.glsl rtIsDecal; RT AO's AOAlpha 3).
	static bool			DecalsTraced();
	// UNOFFICIAL 2026-11-07 the RT scene carries displaced copies of the land / parallax objects (Displacement; RT-DETAIL-GAPS.md 1c)
	static void			DisplacedCopies(bool& Land, bool& Objects);
	// UNOFFICIAL 2026-10-29 hit textures ([Main.Main.RayTracing] HitTextures): the albedo atlas' image index (RGBA8; -1: none). A pass
	// that shades its hits adds it to its images and uses Compute\Rt\RtHit.glsl (rtHitAlbedo: the texture's colour, else the average).
	static int			AlbedoAtlasImage();
	// UNOFFICIAL 2026-10-30 glow textures ([Main.Main.RayTracing] GlowTextures, needs HitTextures): the glow atlas' image index (RGBA8,
	// same slots and texcoords as the albedo atlas; -1: none). A pass adds it to its images, #define RT_GLOW_ATLAS and calls rtHitGlow.
	static int			GlowAtlasImage();
	// UNOFFICIAL 2026-11-02 normal textures ([Main.Main.RayTracing] NormalTextures, with HitTextures): the normal atlas' image index
	// (RGBA8, the same slots; record flag NVR_RT_RECORD_NORMAL; RtHit.glsl rtHitNormalMapped with RT_NORMAL_ATLAS). -1: none.
	// (2026-11-07) [Main.Main.RayTracing] RealNormalMaps (default on with RealTextures) needs no image: the real normal maps go with the
	// real textures (set 1) and set the record flag too; rtHitNormalMapped reads them in every pass that includes RtHit.glsl.
	static int			NormalAtlasImage();
	// UNOFFICIAL 2026-10-29 (rt-lamp-shadows): true while the scene holds the posed skinned actors ([Main.Main.RayTracing] Actors +
	// fork patch 0033; instance mask NVR_RT_MASK_ACTOR = 0x20), so a pass can stop taking people's shadows from elsewhere
	static bool			Actors();
	// UNOFFICIAL 2026-10-30 (rt-ao-sky, GlowDirect): this frame's instances with a glow map (NVR_RT_RECORD_GLOW) as sphere lights: the
	// world bound's centre in scene space (camera relative, as the instances), its radius and the draw's average colour (the record's).
	// (2026-11-07 ptaaa-emissive) + its index in the frame record, its geometry id and triangle count (0: unknown) for PTEmissive
	struct GlowLight { float center[3]; float radius; float rgb[3]; UInt32 record; UInt32 geometryId; UInt32 triangles; };
	static const std::vector<GlowLight>& GlowLights();
	// UNOFFICIAL 2026-11-07 (ptaaa-emissive, src/core/RtEmissiveRow.h) PTEmissive, during a user's Record: the transform of the frame record's
	// instance `Record` (false: not recording, not a glow record, alpha-tested (its bits 8-15 are taken) or traced through a displaced copy);
	// MarkEmissive sets its record's bits 8-15 to Number (the emissive instance's number + 1) for this exchange
	static bool			EmissiveTransform(UInt32 Record, float Transform[3][4]);
	static bool			MarkEmissive(UInt32 Record, UInt32 Number);
	// UNOFFICIAL 2026-10-30 grass ([Main.Main.RayTracing] Grass, needs AlphaTested; GrassRadius, GrassMaxTufts live): the grass is not in
	// the cells' scene graph (the game places its tufts per draw from TallGrassShader's instance table), so each grass pass, right after
	// it is drawn (Render.cpp GrassFirst), hands its tufts here: the model's first tuft is built once (alpha-tested, its card texture in
	// the alpha atlas) and every tuft within GrassRadius of the camera this frame is an instance of it (the tuft's world position and
	// size step; no sway). GrassWanted: worth reading the pass's tufts (the helper runs, Grass and AlphaTested on).
	static bool			GrassWanted();
	// UNOFFICIAL 2026-11-07 (perf-ptcost) how many instances of the exchange being recorded are the hidden first-person body
	// (NVR_RT_CUSTOM_HIDDEN): 0 lets the path tracer's camera ray be one query (RtPtCost.h). Valid inside a user's Record.
	static UInt32		HiddenInstances();
	static void			NoteGrass(NiGeometry* Geometry, IDirect3DBaseTexture9* Texture, const float* Instances, UINT Count, UINT VertsPerTuft,
							const float* ScaleMask, UInt32 AlphaRef);
};
