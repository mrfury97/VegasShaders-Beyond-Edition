#include "AmbientLight.h"
#include "../../core/RtPathTrace.h"
#include "../../core/TemporalBackbone.h"
#include "../../core/ReprojectionMath.h"
#include "../../core/FlickerWatch.h"
#include "../../core/DxvkCompute.h"
#include "../../core/ObjectMotion.h"
#include "../../core/RenderRect.h"
#include "../../core/RtAmbient.h"
#include "../../core/MixCheck.h"
#include "../../core/Upscaler.h"
#include "../../core/CapturedNormals.h"
#include "../../core/FdIndirect.h"
#include "../PBR/PBR.h"

void AmbientLightEffect::RegisterConstants() {
	TheShaderManager->RegisterConstant("TESR_AmbientLightData", &Constants.Data);
	TheShaderManager->RegisterConstant("TESR_AmbientLightData2", &Constants.Data2);
	RegisterSkyConstants();
}

float AmbientLightEffect::AmbientReplaceNow() const {
	return TheShaderManager->GameState.isExterior ? ambientReplace : 0.0f;
}

bool AmbientLightEffect::AmbientReplaceActive() const {
	return ambientReplace > 0.0f && TheShaderManager->GameState.isExterior;
}

void AmbientLightEffect::UpdateSettings() {
	aoMode = std::clamp(TheSettingManager->GetSettingI("Shaders.AmbientLight.Main", "AOMode"), 0, 2);
	skyMode = std::clamp(TheSettingManager->GetSettingI("Shaders.AmbientLight.Main", "SkyMode"), 0, 2);
	giMode = std::clamp(TheSettingManager->GetSettingI("Shaders.AmbientLight.Main", "GIMode"), 0, 4);
	quality = std::clamp(TheSettingManager->GetSettingI("Shaders.AmbientLight.Main", "Quality"), 0, 2);
	rtMultiBounce = TheSettingManager->GetSettingI("Shaders.AmbientLight.Main", "RTMultiBounce") != 0;

	const float aoStrength = std::clamp(TheSettingManager->GetSettingF("Shaders.AmbientLight.AO", "Strength"), 0.0f, 4.0f);
	Constants.Data.x = std::clamp(TheSettingManager->GetSettingF("Shaders.AmbientLight.AO", "Radius"), 10.0f, 1000.0f);
	Constants.Data.y = (aoMode == 0) ? 0.0f : aoStrength;
	Constants.Data.z = 0.0f;
	Constants.Data.w = std::clamp(TheSettingManager->GetSettingF("Shaders.AmbientLight.AO", "DrawDistance"), 500.0f, 50000.0f);
	Constants.Data2.x = std::clamp(TheSettingManager->GetSettingF("Shaders.AmbientLight.AO", "Darkest"), 0.0f, 1.0f);
	Constants.Data2.y = 0.7f;
	Constants.Data2.z = 1.25f;
	Constants.Data2.w = (float)std::clamp(TheSettingManager->GetSettingI("Shaders.AmbientLight.Debug", "DebugView"), 0, 15);
	normalSmoothing = std::clamp(TheSettingManager->GetSettingI("Shaders.AmbientLight.AO", "NormalSmoothing"), 0, 64);
	normalSmoothingWorld = 0.0f;
	horizonBias = 0.0f;
	multiBounceAO = TheSettingManager->GetSettingI("Shaders.AmbientLight.AO", "MultiBounce") != 0;

	skyStrength = std::clamp(TheSettingManager->GetSettingF("Shaders.AmbientLight.Sky", "Strength"), 0.0f, 2.0f);
	skyDistance = std::clamp(TheSettingManager->GetSettingF("Shaders.AmbientLight.Sky", "Distance"), 500.0f, 20000.0f);
	skyDarkenReflections = TheSettingManager->GetSettingI("Shaders.AmbientLight.Sky", "DarkenReflections") != 0;

	giStrengthExterior = std::clamp(TheSettingManager->GetSettingF("Shaders.AmbientLight.GI", "StrengthExterior"), 0.0f, 20.0f);
	giStrengthNight = std::clamp(TheSettingManager->GetSettingF("Shaders.AmbientLight.GI", "StrengthNight"), 0.0f, 20.0f);
	giStrengthInterior = std::clamp(TheSettingManager->GetSettingF("Shaders.AmbientLight.GI", "StrengthInterior"), 0.0f, 20.0f);
	giDistance = std::clamp(TheSettingManager->GetSettingF("Shaders.AmbientLight.GI", "Distance"), 100.0f, 10000.0f);
	ambientReplace = std::clamp(TheSettingManager->GetSettingF("Shaders.AmbientLight.GI", "AmbientReplaceExterior"), 0.0f, 1.0f);
	ambientReplaceInterior = std::clamp(TheSettingManager->GetSettingF("Shaders.AmbientLight.GI", "AmbientReplaceInterior"), 0.0f, 1.0f);
	ambientFloor = std::clamp(TheSettingManager->GetSettingF("Shaders.AmbientLight.GI", "AmbientFloor"), 0.0f, 1.0f);
	ambientFloorInterior = ambientFloor;
	glowStrength = std::clamp(TheSettingManager->GetSettingF("Shaders.AmbientLight.GI", "GlowStrength"), 0.0f, 10.0f);

	// Derive internal raster GI parameters cleanly from GIMode + Quality
	computeGI = (giMode == 1 || giMode == 3);
	giQuality = quality;
	giThickness = 100.0f;
	giThinOcclusion = false;

	const float distScale = std::clamp(giDistance / 2000.0f, 0.25f, 4.0f);
	gridCell = std::clamp((quality == 0 ? 300.0f : quality == 1 ? 200.0f : 180.0f) * distScale, 50.0f, 800.0f);
	gridSteps = quality == 0 ? 5 : quality == 1 ? 6 : 8;
	gridFine = (quality >= 1);
	gridSpread = 0.25f;
	gridBlocking = 1.0f;
	gridScreenStrength = 6.0f + glowStrength * 2.0f;
	gridColour = 0.40f;
	gridWallMemory = true;
	gridLamps = 8.0f;
	gridBounce = (giMode == 2 || giMode == 3) ? (giStrengthExterior * 5.0f) : 0.0f;

	// Always-on proven bug fixes & physical balance
	temporal = true;
	interiorBalance = true;
	exteriorBalance = true;
	interiorBounceShare = 1.0f;
	noEdgeOutline = true;
	edgeReject = true;
	temporalJitterFix = true;
	minReach = true;
	minReachTexels = 0.75f;
	albedoBuffer = true;
	albedoFallbackCap = 0.12f;
	giSingleHistory = true;
	giGrassBlur = true;

	UpdateSkySettings();
	CapturedNormals::SunGIWantsAlbedo = Enabled && (multiBounceAO || giMode > 0);
}

// Half resolution, made the first time it runs (about 29 MB at 1440p: one A32B32G32R32F, four A16B16G16R16F).
// UNOFFICIAL 2026-10-14: the two history buffers too (Temporal; without them it runs as before, history share 0).
void AmbientLightEffect::EnsureBuffers() {
	if (buffersTried) return;
	buffersTried = true;
	// UNOFFICIAL 2026-11-01 LowScaleFullRes ([Shaders.AmbientLight.Main], read when the buffers are made: restart; user: blocks on grass with
	// FSR at RenderScale 0.33 + LowResEffects): with FSR / DLSS at RenderScale 0.5 or less and LowResEffects, this effect runs in the
	// small frame's drawn part, and half of that is a sixth of the screen or less (6 x 6 screen pixels a texel at 0.33). The buffers are
	// then made at the full screen size, so their drawn part is the render size itself: one texel a rendered pixel, at about the cost
	// of half resolution at RenderScale 0.7. Every pass takes its sizes from the buffers (NVR_ALLayout), as with Max Quality.
	bool lowScale = false;
	{
		const bool dlss = TheSettingManager->GetSettingI("Shaders.TAA.DLSS", "Enabled") != 0;
		const bool upscaler = TheSettingManager->GetSettingI("Shaders.TAA.Status", "Enabled") != 0 && (dlss || TheSettingManager->GetSettingI("Shaders.TAA.FSR", "Enabled") != 0);
		const float scale = TheSettingManager->GetSettingF(dlss ? "Shaders.TAA.DLSS" : "Shaders.TAA.FSR", "RenderScale");
		SettingManager::Configuration::ConfigNode afterNode;
		const bool effectsAfter = TheSettingManager->Config.FillNode(&afterNode, "Shaders.TAA.FSR", "EffectsAfterUpscale") && afterNode.BoolValue;
		lowScale = upscaler && scale > 0.0f && scale <= 0.5f && !effectsAfter;
	}
	fullResBuffers = lowScale;
	const int aoDiv = TheSettingManager->SettingsMain.Main.AOLowRes ? 4 : 2;
	const int width = lowScale ? (int)TheRenderManager->width : MaxQuality::Reduced(TheRenderManager->width, aoDiv);
	const int height = lowScale ? (int)TheRenderManager->height : MaxQuality::Reduced(TheRenderManager->height, aoDiv);
	if (lowScale) Logger::Log("UNOFFICIAL AmbientLight: LowScaleFullRes: buffers made at %d x %d (RenderScale 0.5 or less with LowResEffects: one texel a rendered pixel); "
		"restart after changing RenderScale", width, height);
	// UNOFFICIAL 2026-11-09 (rt-review; docs/next/RT-PT-REVIEW-2026-11-09.md section 6) SlimPrep ([Shaders.AmbientLight.Main], read here: restart):
	// the prep holds two numbers a texel (x the view depth, y the packed normal; z and w have been 0 since the screen bounce went, 10-14) in a
	// four-number format, 16 bytes a texel. It is the most-read texture of the effect: Estimate takes 17 texels of it a pixel, each smoothing
	// pass 7. With two numbers a texel (G32R32F, 8 bytes, the same precision) those reads move half the memory: the part that costs on the
	// older cards (players' profiles: Estimate 0.8-1.7 ms and prepare + smooth 0.5 ms on a GTX 1070 / 680, 0.1-0.3 ms on RTX cards). Not
	// with AmbientLightSmoothCompute (off by default: it copies a four-number buffer into the prep). false = the old format.
	// Always use SlimPrep (G32R32F, 8B/texel) on Vulkan-only AmbientLight (half memory bandwidth, identical precision).
	bool slimPrep = true;
	TheTextureManager->InitTexture("NVR_AmbientLightPrep", &prepTexture, &prepSurface, width, height, D3DFMT_G32R32F);
	if (!prepTexture) {
		slimPrep = false;
		TheTextureManager->InitTexture("NVR_AmbientLightPrep", &prepTexture, &prepSurface, width, height, D3DFMT_A32B32G32R32F);
	}
	Logger::Log("UNOFFICIAL AmbientLight: prep %d x %d, %s", width, height, slimPrep ? "two numbers a texel (SlimPrep, 8 bytes)" : "four numbers a texel (16 bytes)");
	TheTextureManager->InitTexture("NVR_AmbientLight0", &bufferTexture[0], &bufferSurface[0], width, height, D3DFMT_A16B16G16R16F);
	TheTextureManager->InitTexture("NVR_AmbientLight1", &bufferTexture[1], &bufferSurface[1], width, height, D3DFMT_A16B16G16R16F);
	TheTextureManager->InitTexture("NVR_AmbientLightBent", &bentTexture, &bentSurface, width, height, D3DFMT_A16B16G16R16F);
	TheTextureManager->InitTexture("NVR_AmbientLightHistory0", &historyTexture[0], &historySurface[0], width, height, D3DFMT_A16B16G16R16F);
	TheTextureManager->InitTexture("NVR_AmbientLightHistory1", &historyTexture[1], &historySurface[1], width, height, D3DFMT_A16B16G16R16F);
	TheTextureManager->InitTexture("NVR_AmbientLightOcclusion0", &occlusionHistory[0], &occlusionHistorySurface[0], width, height, D3DFMT_A16B16G16R16F);
	TheTextureManager->InitTexture("NVR_AmbientLightOcclusion1", &occlusionHistory[1], &occlusionHistorySurface[1], width, height, D3DFMT_A16B16G16R16F);
	// UNOFFICIAL 2026-10-18 (ambfix2) indoor balance: 32 x 18 samples (16 x 9 texels) of the picture's light, the occlusion's darkening and the bounce,
	// and their average with the bounce's scale (1 x 1, one read while the other is written).
	TheTextureManager->InitTexture("NVR_AmbientLightStats", &statsTexture, &statsSurface, StatsWidth, StatsHeight, D3DFMT_A32B32G32R32F);
	TheTextureManager->InitTexture("NVR_AmbientLightBalance0", &balanceTexture[0], &balanceSurface[0], 1, 1, D3DFMT_A32B32G32R32F);
	TheTextureManager->InitTexture("NVR_AmbientLightBalance1", &balanceTexture[1], &balanceSurface[1], 1, 1, D3DFMT_A32B32G32R32F);
}

// UNOFFICIAL 2026-10-14 light grid: the sun map (256^2 R32F + depth) and the atlas pairs (128^2 A16B16G16R16F), about 0.9 MB.
void AmbientLightEffect::EnsureGridBuffers() {
	if (gridBuffersTried) {
		if (!gridSunDepth)
			TheRenderManager->device->CreateDepthStencilSurface(GridSunMapSize, GridSunMapSize, D3DFMT_D24S8, D3DMULTISAMPLE_NONE, 0, true, &gridSunDepth, NULL);
		gridColorReady = gridSunColorSurface && gridWaveColorSurface[0] && gridWaveColorSurface[1] && gridAccumColorSurface[0] && gridAccumColorSurface[1];
		return;
	}
	gridBuffersTried = true;
	TheTextureManager->InitTexture("NVR_GridSunDepth", &gridSunTexture, &gridSunSurface, GridSunMapSize, GridSunMapSize, D3DFMT_R32F);
	TheRenderManager->device->CreateDepthStencilSurface(GridSunMapSize, GridSunMapSize, D3DFMT_D24S8, D3DMULTISAMPLE_NONE, 0, true, &gridSunDepth, NULL);
	TheTextureManager->InitTexture("NVR_GridWave0", &gridWave[0], &gridWaveSurface[0], GridAtlasWidth, GridAtlasSize, D3DFMT_A16B16G16R16F);
	TheTextureManager->InitTexture("NVR_GridWave1", &gridWave[1], &gridWaveSurface[1], GridAtlasWidth, GridAtlasSize, D3DFMT_A16B16G16R16F);
	TheTextureManager->InitTexture("NVR_GridAccum0", &gridAccum[0], &gridAccumSurface[0], GridAtlasWidth, GridAtlasSize, D3DFMT_A16B16G16R16F);
	TheTextureManager->InitTexture("NVR_GridAccum1", &gridAccum[1], &gridAccumSurface[1], GridAtlasWidth, GridAtlasSize, D3DFMT_A16B16G16R16F);
	TheTextureManager->InitTexture("NVR_GridScreen0", &gridScreen[0], &gridScreenSurface[0], GridAtlasWidth, GridAtlasSize, D3DFMT_A16B16G16R16F);
	TheTextureManager->InitTexture("NVR_GridScreen1", &gridScreen[1], &gridScreenSurface[1], GridAtlasWidth, GridAtlasSize, D3DFMT_A16B16G16R16F);
	TheTextureManager->InitTexture("NVR_GridScreenColor0", &gridScreenColor[0], &gridScreenColorSurface[0], GridAtlasWidth, GridAtlasSize, D3DFMT_A16B16G16R16F);
	TheTextureManager->InitTexture("NVR_GridScreenColor1", &gridScreenColor[1], &gridScreenColorSurface[1], GridAtlasWidth, GridAtlasSize, D3DFMT_A16B16G16R16F);
	// UNOFFICIAL 2026-10-22 (lightgrid2) GridWallMemory: made even when it is off (128 KB each), so switching it on needs no restart.
	TheTextureManager->InitTexture("NVR_GridScreenWalls0", &gridScreenWalls[0], &gridScreenWallsSurface[0], GridAtlasWidth, GridAtlasSize, D3DFMT_A16B16G16R16F);
	TheTextureManager->InitTexture("NVR_GridScreenWalls1", &gridScreenWalls[1], &gridScreenWallsSurface[1], GridAtlasWidth, GridAtlasSize, D3DFMT_A16B16G16R16F);
	if (!gridScreenWallsSurface[0] || !gridScreenWallsSurface[1])
		Logger::Log("UNOFFICIAL AmbientLight: light grid wall memory buffers could not be made; GridWallMemory stays off.");
	TheTextureManager->InitTexture("NVR_GridGeometry", &gridGeometry, &gridGeometrySurface, GridAtlasWidth, GridAtlasSize, D3DFMT_A16B16G16R16F);
	TheTextureManager->InitTexture("NVR_GridSunColor", &gridSunColorTexture, &gridSunColorSurface, GridSunMapSize, GridSunMapSize, D3DFMT_A8R8G8B8);
	TheTextureManager->InitTexture("NVR_GridWaveColor0", &gridWaveColor[0], &gridWaveColorSurface[0], GridAtlasWidth, GridAtlasSize, D3DFMT_A16B16G16R16F);
	TheTextureManager->InitTexture("NVR_GridWaveColor1", &gridWaveColor[1], &gridWaveColorSurface[1], GridAtlasWidth, GridAtlasSize, D3DFMT_A16B16G16R16F);
	TheTextureManager->InitTexture("NVR_GridAccumColor0", &gridAccumColor[0], &gridAccumColorSurface[0], GridAtlasWidth, GridAtlasSize, D3DFMT_A16B16G16R16F);
	TheTextureManager->InitTexture("NVR_GridAccumColor1", &gridAccumColor[1], &gridAccumColorSurface[1], GridAtlasWidth, GridAtlasSize, D3DFMT_A16B16G16R16F);
	gridColorReady = gridSunColorSurface && gridWaveColorSurface[0] && gridWaveColorSurface[1] && gridAccumColorSurface[0] && gridAccumColorSurface[1];
	if (!gridColorReady) {
		Logger::Log("UNOFFICIAL AmbientLight: light grid colour buffers could not be made; the bounce takes one ground colour.");
	}
	if (!gridSunSurface || !gridSunDepth || !gridWaveSurface[0] || !gridWaveSurface[1] || !gridAccumSurface[0] || !gridAccumSurface[1] || !gridGeometrySurface)
		Logger::Log("UNOFFICIAL AmbientLight: light grid buffers could not be made; GridBounce stays off.");
}

// Called by ShadowManager with the sun's direction while it draws the sun's shadow maps (outdoors): draw the grid's sun map this
// frame? Every 4th frame, at once when the grid has to move (the player walked into another cell), never with the sun down.
bool AmbientLightEffect::WantsGridSunMap(const D3DXVECTOR3& sunDir) {
	gridSunFresh = false;
	gridSunPropagateDue = false;
	gridSunActive = false;
	const bool wantGrid = (giMode == 2 || giMode == 3) || (giMode == 4 && !RtAmbient::GIReady());
	if (!Enabled || !IsLoaded() || !ExtOn() || !wantGrid || giStrengthExterior <= 0.0f || sunDir.z < 0.03f || TheShaderManager->GameState.isUnderwater) return false;
	EnsureGridBuffers();
	if (!gridSunSurface || !gridSunDepth || !gridWaveSurface[0] || !gridWaveSurface[1] || !gridAccumSurface[0] || !gridAccumSurface[1] || !gridGeometrySurface) return false;
	gridSunActive = true;
	bool needSunMap = false;
	const bool needPropagate = GridMoveOrDue(true, &sunDir, &needSunMap);
	if (needSunMap) return true;
	if (needPropagate) gridSunPropagateDue = true;
	return false;
}

// The grid's corner for the camera now (with ±0.35-cell hysteresis to avoid cell-edge ping-pong), and event-driven rebuild due check.
bool AmbientLightEffect::GridMoveOrDue(bool isSun, const D3DXVECTOR3* sunDir, bool* outNeedSunMap) {
	const NiPoint3 camera = WorldSceneGraph->camera->m_worldTransform.pos;
	const double cam[3] = { camera.x, camera.y, camera.z };
	const double halfCells[3] = { 16.0, 16.0, 8.0 };
	const double cell = gridCell;
	const double fineCell = cell / 4.0;
	const bool fresh = !gridValid || TheShaderManager->GameState.isCellChanged || TheShaderManager->GameState.isCameraCut || (gridLastWasSun != isSun);

	bool coarseMoved = fresh;
	bool fineMoved = fresh || !gridFineValid;
	for (int i = 0; i < 3; i++) {
		if (fresh) {
			gridPendingOrigin[i] = floor(cam[i] / cell + 0.5) * cell - halfCells[i] * cell;
		} else {
			const double curCenter = gridOrigin[i] + halfCells[i] * cell;
			if (fabs(cam[i] - curCenter) >= 0.85 * cell) {
				gridPendingOrigin[i] = floor(cam[i] / cell + 0.5) * cell - halfCells[i] * cell;
				if (gridPendingOrigin[i] != gridOrigin[i]) coarseMoved = true;
			} else {
				gridPendingOrigin[i] = gridOrigin[i];
			}
		}
		if (fresh || !gridFineValid) {
			gridPendingOrigin1[i] = floor(cam[i] / fineCell + 0.5) * fineCell - halfCells[i] * fineCell;
		} else {
			const double curFineCenter = gridOrigin1[i] + halfCells[i] * fineCell;
			if (fabs(cam[i] - curFineCenter) >= 0.85 * fineCell) {
				gridPendingOrigin1[i] = floor(cam[i] / fineCell + 0.5) * fineCell - halfCells[i] * fineCell;
				if (gridPendingOrigin1[i] != gridOrigin1[i]) fineMoved = true;
			} else {
				gridPendingOrigin1[i] = gridOrigin1[i];
			}
		}
	}

	gridFramesSinceUpdate++;
	bool due = coarseMoved;
	if (isSun) {
		gridSunMapFramesSinceDraw++;
		const bool sunMoved = !gridSunLastDirValid || !sunDir || D3DXVec3Dot(sunDir, &gridSunLastDir) < 0.99985f;	// ~1.0 deg
		const D3DXVECTOR4& sc = TheShaderManager->ShaderConst.sunColor;
		const bool colorMoved = fabsf(sc.x - gridSunLastColor.x) > 0.03f || fabsf(sc.y - gridSunLastColor.y) > 0.03f || fabsf(sc.z - gridSunLastColor.z) > 0.03f;
		const bool needSunMap = coarseMoved || sunMoved || !gridValid || !gridSunLastDirValid || (gridSunMapFramesSinceDraw >= 240u);
		due = needSunMap || (colorMoved && gridFramesSinceUpdate >= 8u) || (gridFine && fineMoved && gridFramesSinceUpdate >= 12u) || (gridFramesSinceUpdate >= 60u);
		if (outNeedSunMap) *outNeedSunMap = needSunMap;
	} else {
		due = due || (gridFramesSinceUpdate >= 10u);
		if (outNeedSunMap) *outNeedSunMap = false;
	}

	if (coarseMoved) {	// UNOFFICIAL 2026-11-01 (SessionLog / frame journal)
		SessionLog::Count.gridRebuilds++;
		FRAME_JOURNAL("AmbientLight light grid rebuilt (%s)", gridValid ? "moved a cell" : "no grid yet");
	}
	return due;
}

// As ShadowsExteriorEffect::GetCascadeViewProj, for a fixed box: the grid (32 x 32 x 16 cells), seen from the sun, in
// camera-relative space; rounded to whole map texels so it holds still while the grid does.
D3DXMATRIX AmbientLightEffect::GridSunViewProj(const D3DXVECTOR3& sunDir) {
	const NiPoint3 camera = WorldSceneGraph->camera->m_worldTransform.pos;
	const float cell = gridCell;
	const float radius = 24.0f * cell;	// half the box's diagonal: sqrt(16^2 + 16^2 + 8^2) cells
	D3DXVECTOR3 centre((float)(gridPendingOrigin[0] + 16.0 * cell - camera.x), (float)(gridPendingOrigin[1] + 16.0 * cell - camera.y),
		(float)(gridPendingOrigin[2] + 8.0 * cell - camera.z));
	D3DXVECTOR3 eye = centre + sunDir * radius;
	D3DXVECTOR3 up = fabsf(sunDir.z) > 0.999f ? D3DXVECTOR3(0.0f, 1.0f, 0.0f) : D3DXVECTOR3(0.0f, 0.0f, 1.0f);
	D3DXMATRIX view, proj, viewProj;
	D3DXMatrixLookAtRH(&view, &eye, &centre, &up);
	D3DXMatrixOrthoOffCenterRH(&proj, -radius, radius, -radius, radius, 0.0f, 2.0f * radius);
	viewProj = view * proj;
	const float size = (float)GridSunMapSize;
	D3DXVECTOR4 origin(-camera.x, -camera.y, -camera.z, 1.0f);
	D3DXVec4Transform(&origin, &origin, &viewProj);
	D3DXVec4Scale(&origin, &origin, size / 2.0f);
	D3DXVECTOR4 rounded(roundf(origin.x), roundf(origin.y), origin.z, origin.w);
	proj._41 += (rounded.x - origin.x) * 2.0f / size;
	proj._42 += (rounded.y - origin.y) * 2.0f / size;
	viewProj = view * proj;

	ShadowsExteriorEffect* shadows = TheShaderManager->Effects.ShadowsExteriors;
	gridSunMap.Forms = shadows->ShadowMaps[ShadowManager::MapMiddle].Forms;
	gridSunMap.Forms.Lod = false;
	gridSunMap.Forms.Actors = false;
	gridSunMap.Forms.Apparatus = false;
	gridSunMap.Forms.Books = false;
	gridSunMap.Forms.Containers = false;
	gridSunMap.Forms.Furniture = false;
	gridSunMap.Forms.Misc = false;
	gridSunMap.Forms.AlphaEnabled = false;
	const float texelWorld = 2.0f * radius / size;
	gridSunMap.Forms.MinRadius = (std::max)(gridSunMap.Forms.OrigMinRadius * radius / size, 0.75f * texelWorld);
	gridSunLastDir = sunDir;
	gridSunLastDirValid = true;
	gridSunMap.ShadowMapResolution = size;
	gridSunMap.ShadowMapInverseResolution = 1.0f / size;
	gridSunMap.ShadowMapRadius = radius;
	gridSunMap.ShadowMapNear = 0.0f;
	gridSunMap.CustomClearRequired = false;
	gridSunMap.ClearColor = D3DXVECTOR4(1.0f, 0.0f, 0.0f, 1.0f);
	gridSunMap.ShadowMapViewPort = { 0, 0, (DWORD)GridSunMapSize, (DWORD)GridSunMapSize, 0.0f, 1.0f };
	gridSunMap.CameraTranslation = D3DXVECTOR3(camera.x, camera.y, camera.z);
	NiFrustum frustum(-radius, radius, radius, -radius, 0.0f, 2.0f * radius, true);
	TheCameraManager->SetFrustumPlanes(&gridSunMap.ShadowMapFrustumPlanes, &viewProj, eye, frustum);
	gridSunMap.ShadowMapFrustumPlanes.SetActivePlaneState(62);

	// The map's clip space <-> the grid's own space (relative to its corner), through camera-relative space now.
	D3DXMATRIX inverse, toGrid, fromGrid;
	D3DXMatrixInverse(&inverse, NULL, &viewProj);
	D3DXMatrixTranslation(&toGrid, (float)(camera.x - gridPendingOrigin[0]), (float)(camera.y - gridPendingOrigin[1]), (float)(camera.z - gridPendingOrigin[2]));
	D3DXMatrixTranslation(&fromGrid, (float)(gridPendingOrigin[0] - camera.x), (float)(gridPendingOrigin[1] - camera.y), (float)(gridPendingOrigin[2] - camera.z));
	gridSunToGrid = inverse * toGrid;
	gridToSun = fromGrid * viewProj;
	gridSunTexel = 2.0f * radius / size;
	gridSunFresh = true;
	gridSunMapFramesSinceDraw = 0;
	return viewProj;
}

// UNOFFICIAL 2026-10-22 (lightgrid2) GridLamps: the lamps that can reach the grid (the shadow slots' lamps and the tracked ones, as
// ShaderManager listed them this frame), nearest first, at most GridLampsMax, into NVR_GridLamps / NVR_GridLampColors (relative to the
// camera now; colour linear x dimmer). Returns how many (0 also when the setting is off or the shader lacks the parameters).
int AmbientLightEffect::FillGridLamps(D3DXVECTOR4* outPos, D3DXVECTOR4* outColor) {
	if (gridLamps <= 0.0f || !outPos || !outColor) return 0;
	struct Lamp { D3DXVECTOR4 pos, colour; float distance; };
	Lamp lamps[ShadowCubeMapsMax + TrackedLightsMax];
	int found = 0;
	const NiPoint3 camera = WorldSceneGraph->camera->m_worldTransform.pos;
	const float cell = gridCell;
	// The grid's box relative to the camera (the corner the grid is being made for).
	const float lo[3] = { (float)(gridPendingOrigin[0] - camera.x), (float)(gridPendingOrigin[1] - camera.y), (float)(gridPendingOrigin[2] - camera.z) };
	const float hi[3] = { lo[0] + 32.0f * cell, lo[1] + 32.0f * cell, lo[2] + 16.0f * cell };
	auto add = [&](const D3DXVECTOR4& p, const D3DXVECTOR4& c) {
		if (p.w <= 10.0f || c.w <= 0.0f || found >= ShadowCubeMapsMax + TrackedLightsMax) return;
		const D3DXVECTOR3 rel(p.x - camera.x, p.y - camera.y, p.z - camera.z);
		const float r[3] = { rel.x, rel.y, rel.z };
		for (int i = 0; i < 3; i++) if (r[i] < lo[i] - p.w || r[i] > hi[i] + p.w) return;	// cannot reach the grid
		for (int i = 0; i < found; i++)	// the same lamp in both lists
			if (fabsf(lamps[i].pos.x - rel.x) < 1.0f && fabsf(lamps[i].pos.y - rel.y) < 1.0f && fabsf(lamps[i].pos.z - rel.z) < 1.0f) return;
		const float dimmer = c.w;
		lamps[found++] = { D3DXVECTOR4(rel.x, rel.y, rel.z, p.w),
			D3DXVECTOR4(powf((std::max)(c.x, 0.0f), 2.2f) * dimmer, powf((std::max)(c.y, 0.0f), 2.2f) * dimmer, powf((std::max)(c.z, 0.0f), 2.2f) * dimmer, 0.0f),
			D3DXVec3Length(&rel) };
	};
	ShaderManager* sm = TheShaderManager;
	for (int s = 0; s < ShadowCubeMapsMax; s++) add(sm->BatchLightPosition[s], sm->BatchLightColor[s]);
	for (int t = 0; t < TrackedLightsMax; t++) add(sm->LightPosition[t], sm->LightColor[ShadowCubeMapsScreen + t]);
	std::sort(lamps, lamps + found, [](const Lamp& a, const Lamp& b) { return a.distance < b.distance; });
	found = (std::min)(found, GridLampsMax);
	for (int i = 0; i < found; i++) { outPos[i] = lamps[i].pos; outColor[i] = lamps[i].colour; }
	for (int i = found; i < GridLampsMax; i++) { outPos[i] = D3DXVECTOR4(0, 0, 0, 0); outColor[i] = D3DXVECTOR4(0, 0, 0, 0); }
	return found;
}

// The grid, every few frames: pure-Vulkan screen memory, inject, and spread via RenderGridExt.
void AmbientLightEffect::RenderGrid(IDirect3DDevice9* Device, bool sun, bool screen) {
	if (!ExtOn()) { gridValid = false; return; }
	screen = screen && gridScreenSurface[0] && gridScreenSurface[1] && gridScreenColorSurface[0] && gridScreenColorSurface[1];
	const bool walls = screen && gridWallMemory && gridScreenWallsSurface[0] && gridScreenWallsSurface[1];
	static GpuTimer gridTimer("  Ambient light grid (inject + spread)");
	GpuProfileScope gpu(gridTimer, Device);
	const NiPoint3 camera = WorldSceneGraph->camera->m_worldTransform.pos;
	D3DXVECTOR4 origin((float)(gridPendingOrigin[0] - camera.x), (float)(gridPendingOrigin[1] - camera.y), (float)(gridPendingOrigin[2] - camera.z), gridCell);
	const bool colour = gridColorReady && gridWaveColorSurface[0] && gridAccumColorSurface[0];
	D3DXVECTOR4 data(gridBounce, gridSpread, gridSunTexel, colour && gridSunHasColor ? 1.0f : 0.0f);
	const D3DXVECTOR4& sunColor = TheShaderManager->ShaderConst.sunColor;
	D3DXVECTOR4 light(powf((std::max)(sunColor.x, 0.0f), 2.2f), powf((std::max)(sunColor.y, 0.0f), 2.2f), powf((std::max)(sunColor.z, 0.0f), 2.2f), 1.0f);
	const bool keep = gridScreenValid && !TheShaderManager->GameState.isCameraCut;
	D3DXVECTOR4 shift(keep ? (float)((gridPendingOrigin[0] - gridScreenOrigin[0]) / gridCell) : 0.0f,
		keep ? (float)((gridPendingOrigin[1] - gridScreenOrigin[1]) / gridCell) : 0.0f,
		keep ? (float)((gridPendingOrigin[2] - gridScreenOrigin[2]) / gridCell) : 0.0f, keep ? 1.0f : 0.0f);
	const bool fine = sun && gridFine;
	int extAccum = 0;
	if (RenderGridExt(sun, screen, fine, walls, colour, origin, data, light, shift, extAccum)) {
		gridAccumIndex = extAccum;
		gridColorValid = colour;
		for (int i = 0; i < 3; i++) gridOrigin[i] = gridPendingOrigin[i];
		for (int i = 0; i < 3; i++) gridOrigin1[i] = gridPendingOrigin1[i];
		gridFineValid = fine;
		gridValid = true;
		gridRenderedFrame = TheFrameRateManager->FrameNumber;
		gridFramesSinceUpdate = 0;
		gridLastWasSun = sun;
		if (sun) gridSunLastColor = D3DXVECTOR3(sunColor.x, sunColor.y, sunColor.z);
		static bool logged = false;
		if (!logged) Logger::Log("UNOFFICIAL AmbientLight: light grid running (Vulkan, cell %.0f units, %d steps, sun map %s, screen memory %s).",
			gridCell, gridSteps, sun ? "yes" : "no", screen ? "yes" : "no");
		logged = true;
	} else {
		gridValid = false;
		static bool reported = false;
		if (!reported) Logger::Log("UNOFFICIAL AmbientLight: Vulkan light grid render failed.");
		reported = true;
	}
}

bool AmbientLightEffect::ShouldRender() {
	if (RtPathTrace::Replacing()) return false;
	return Enabled && IsLoaded() && ExtOn() && !TheShaderManager->GameState.isUnderwater;
}

void AmbientLightEffect::OnDeviceLost(bool /*shutdown*/) {
	if (gridSunDepth) { gridSunDepth->Release(); gridSunDepth = nullptr; }
	ReleaseRtDynamicTextures();
	gridValid = false;
	gridFineValid = false;
	gridScreenValid = false;
	gridWallsValid = false;
	gridColorReady = false;
	gridSunHasColor = false;
	gridColorValid = false;
}

// Pure-Vulkan Prepare + 2-pass NormalSmoothing drawn BEFORE the sky pass so Skylighting reads smoothed normals.
bool AmbientLightEffect::RenderPrepare(IDirect3DDevice9* Device) {
	prepared = false;
	if (normalSmoothing <= 0 || !ExtOn()) return false;
	if (TheShaderManager->Effects.Normals->Smoothed()) return false;
	EnsureBuffers();
	D3DVIEWPORT9 original = {};
	D3DSURFACE_DESC half = {};
	if (!prepTexture || !prepSurface || !bufferTexture[1] || !bufferSurface[1] ||
		FAILED(Device->GetViewport(&original)) || FAILED(bufferSurface[1]->GetDesc(&half))) return false;
	RenderRect::WholeViewport(Device, original);
	D3DVIEWPORT9 reduced = original;
	reduced.Width = half.Width;
	reduced.Height = half.Height;
	D3DVIEWPORT9 reducedRect = reduced;
	if (RenderRect::Active()) {
		reducedRect.Width = RenderRect::Width(half.Width);
		reducedRect.Height = RenderRect::Height(half.Height);
	}
	D3DXVECTOR4 layout((float)half.Width / original.Width, (float)half.Height / original.Height, 1.0f / half.Width, 1.0f / half.Height);
	D3DXVECTOR4 edges((float)normalSmoothing, horizonBias * (3.14159265f / 180.0f), normalSmoothingWorld, 0.0f);

	static GpuTimer timer("  Ambient light prepare + smooth (half)");
	GpuProfileScope gpu(timer, Device);

	// Direct UBO pack for Prepare + Smooth (zero D3DX calls)
	// Uses same ALExtConstants layout declared below via a forward helper; see RenderPrepareExt below.
	IDirect3DBaseTexture9* prepareTextures[] = { ExtFileTexture("TESR_DepthBuffer"), ExtFileTexture("TESR_NormalsBuffer"), TheTextureManager->DepthTextureViewModel };
	extern bool AmbientLight_PackAndDrawPrepare(AmbientLightEffect& self, const D3DXVECTOR4& layout, const D3DXVECTOR4& edges,
		IDirect3DBaseTexture9* const* prepareTextures, const D3DVIEWPORT9& reducedRect);
	prepared = AmbientLight_PackAndDrawPrepare(*this, layout, edges, prepareTextures, reducedRect);
	static int reported = -1;
	if ((prepared ? 1 : 0) != reported) {
		reported = prepared ? 1 : 0;
		Logger::Log("UNOFFICIAL AmbientLight: NormalSmoothing %s.", prepared ? "on (Vulkan)" : "NOT drawn this frame (a draw failed)");
	}
	return prepared;
}

// UNOFFICIAL 2026-10-25 (NVR DXVK) NvrDxvkPasses: see AmbientLight.h and src\hlsl\NewVegas\Compute\AmbientLight.glsl.
namespace {
	// Each pass's fragment shader and its textures (set 1, binding = slot = index); Optional: the ones the shader reads only behind a
	// constant that is off whenever the D3D9 pass leaves that stage unbound (a stand-in texture is bound there then).
	// Gi (UNOFFICIAL 2026-10-27, ComputeGI): 1 = the 48-byte push block (ALExtPushGI).
	struct ALExtShader { const char* Spv; UINT Textures; UINT Optional; UINT Gi; };
	const ALExtShader ALExtShaders[AmbientLightEffect::ExtShaderCount] = {
		{ "AmbientLightPrepare",    3,  0 },		// depth, normals, view model
		{ "AmbientLightSmoothPass", 1,  0 },		// prep (X) / buffer 1 (Y)
		{ "AmbientLightEstimate",   3,  1u << 2 },	// prep, blue noise, optional RT GI (MRT0 buffer, MRT1 bent normal)
		{ "AmbientLightBlurPass",   3,  1u << 2 },	// depth, buffer, optional material (GIGrassBlur)
		{ "AmbientLightAccumulate", 5,  1u << 3 },	// buffer, prep, last occlusion history, optional ObjectMotion, bent normal
		{ "AmbientLightStats",      9,  (1u << 6) | (1u << 7) | (1u << 8) },	// source, depth, view model, occlusion history, normals, grid, grid colour, albedo, material
		{ "AmbientLightReduce",     2,  0 },		// stats, last balance
		// source, SunFar, depth, normals, point shadows, sky, view model, occlusion history, grid wave stage, grid, grid colour, balance, buffer, albedo, shading normals, material
		{ "AmbientLightApply",      16, (1u << 1) | (1u << 5) | (1u << 8) | (1u << 9) | (1u << 10) | (1u << 11) | (1u << 13) | (1u << 14) | (1u << 15) },
		{ "AmbientLightScreen",     6,  1u << 2 },	// screen memory, its colour, its walls, depth, normals, source
		{ "AmbientLightInject",     5,  0x1F },		// sun depth, sun colour, screen memory, its colour, wall memory
		{ "AmbientLightPropagate",  5,  (1u << 3) | (1u << 4) },	// geometry, wave, accum, wave colour, accum colour
		{ "AmbientLightGILight",      1,  0, 0 },
		{ "AmbientLightEstimate-gi0", 3,  0, 1 },
		{ "AmbientLightEstimate-gi1", 3,  0, 1 },
		{ "AmbientLightEstimate-gi2", 3,  0, 1 },
		{ "AmbientLightGIAccumulate", 6,  1u << 4, 0 },
		{ "AmbientLightApply-gi",      17, (1u << 1) | (1u << 5) | (1u << 8) | (1u << 9) | (1u << 10) | (1u << 11) | (1u << 13) | (1u << 15) | (1u << 16), 0 },
		{ "AmbientLightApply-gi-fast", 17, (1u << 1) | (1u << 5) | (1u << 8) | (1u << 9) | (1u << 10) | (1u << 11) | (1u << 13) | (1u << 15) | (1u << 16), 0 },
		{ "AmbientLightEstimateRT",   3,  0, 0 },	// prep, traced vis, bounce light (MRT0 buffer, MRT1 bent normal)
	};
	static_assert(_countof(ALExtShaders) == AmbientLightEffect::ExtShaderCount, "ALExtShaders matches ExtShader enum");
	struct ALExtPush {	// AmbientLight.glsl's push block, 32 bytes
		D3DXVECTOR4	frame;
		UINT32		pointClamp, linearClamp, pointWrap, variant;
	};
	static_assert(sizeof(ALExtPush) == 32, "AmbientLight.glsl push block");
	struct ALExtPushGI {	// the same with NVR_GI defined (AmbientLight.glsl), 48 bytes: ComputeGI's GI pass
		ALExtPush	base;
		D3DXVECTOR4	gi;		// x thickness, y unused, z strength, w 1 = ThinOcclusion
	};
	static_assert(sizeof(ALExtPushGI) == 48, "AmbientLight.glsl push block (NVR_GI)");
	// AmbientLight.glsl's constants block (std140: matrices then float4s, as stored).
	const char* const ALExtMatrices[] = { "TESR_ProjectionTransform", "TESR_InvProjectionTransform", "TESR_ViewTransform", "NVR_ALReproject",
		"NVR_GridSunToGrid", "NVR_GridToSun" };
	const char* const ALExtVectors[] = { "TESR_AmbientLightData", "TESR_AmbientLightData2", "TESR_ReciprocalResolution", "NVR_ALLayout",
		"NVR_ALFlags", "NVR_ALInterior", "NVR_ALScene", "NVR_ALTemporal", "NVR_ALEdges", "TESR_WaterSettings", "TESR_ShadowData",
		"TESR_ShadowFade", "TESR_SkyColor", "TESR_SunAmbient", "TESR_SunDirection", "TESR_AmbientOcclusionSky5", "TESR_AmbientOcclusionData",
		"TESR_DepthConstants", "TESR_CameraData", "TESR_CameraPosition", "NVR_SunFarFlags", "NVR_GridOrigin", "NVR_GridOrigin1", "NVR_GridData",
		"NVR_GridLight", "NVR_GridStep", "NVR_GridShift", "NVR_GridScreen", "NVR_GridWalls", "NVR_GridLampInfo" };
	const char* const ALExtArrays[] = { "NVR_GridLamps", "NVR_GridLampColors" };
	const char* const ALExtTailVectors[] = { "TESR_RenderScale", "NVR_ALReach", "NVR_ALBump" };
	struct ALExtConstants {
		D3DXMATRIX	matrices[_countof(ALExtMatrices)];
		D3DXVECTOR4	vectors[_countof(ALExtVectors)];
		D3DXVECTOR4	arrays[_countof(ALExtArrays)][AmbientLightEffect::GridLampsMax];
		D3DXVECTOR4	tailVectors[_countof(ALExtTailVectors)];
	};
	static_assert(_countof(ALExtMatrices) == 6 && _countof(ALExtVectors) == 30 && _countof(ALExtArrays) == 2 && _countof(ALExtTailVectors) == 3, "ALExtConstants layout");

	inline D3DXVECTOR4 ReadConstVec4(const char* name) {
		if (!TheShaderManager) return D3DXVECTOR4(0.0f, 0.0f, 0.0f, 0.0f);
		auto it = TheShaderManager->FindConstant(name);
		return (it != TheShaderManager->ConstantsTable.end() && it->second) ? *it->second : D3DXVECTOR4(0.0f, 0.0f, 0.0f, 0.0f);
	}

	inline void FillBaseUbo(const AmbientLightEffect& self, ALExtConstants& c) {
		c = {};
		c.matrices[0] = TheRenderManager->projMatrix;
		c.matrices[1] = TheRenderManager->InvProjMatrix;
		c.matrices[2] = TheRenderManager->viewMatrix;
		D3DXMatrixIdentity(&c.matrices[3]);
		c.matrices[4] = self.gridSunToGrid;
		c.matrices[5] = self.gridToSun;
		c.vectors[0]  = self.Constants.Data;
		c.vectors[1]  = self.Constants.Data2;
		c.vectors[2]  = TheShaderManager->ShaderConst.ReciprocalResolution;
		c.vectors[9]  = ReadConstVec4("TESR_WaterSettings");
		c.vectors[10] = ReadConstVec4("TESR_ShadowData");
		c.vectors[11] = ReadConstVec4("TESR_ShadowFade");
		c.vectors[12] = TheShaderManager->ShaderConst.skyColor;
		c.vectors[13] = TheShaderManager->ShaderConst.sunAmbient;
		c.vectors[14] = TheShaderManager->ShaderConst.SunDir;
		c.vectors[15] = ReadConstVec4("TESR_AmbientOcclusionSky5");
		c.vectors[16] = ReadConstVec4("TESR_AmbientOcclusionData");
		c.vectors[17] = TheRenderManager->DepthConstants;
		c.vectors[18] = TheRenderManager->CameraData;
		c.vectors[19] = TheRenderManager->CameraPosition;
		c.tailVectors[0] = RenderRect::Active()
			? D3DXVECTOR4(RenderRect::ScaleX, RenderRect::ScaleY, 1.0f / RenderRect::ScaleX, 1.0f / RenderRect::ScaleY)
			: D3DXVECTOR4(1.0f, 1.0f, 1.0f, 1.0f);
	}
}

bool AmbientLight_PackAndDrawPrepare(AmbientLightEffect& self, const D3DXVECTOR4& layout, const D3DXVECTOR4& edges,
	IDirect3DBaseTexture9* const* prepareTextures, const D3DVIEWPORT9& reducedRect) {
	ALExtConstants c;
	FillBaseUbo(self, c);
	c.vectors[3] = layout;
	c.vectors[8] = edges;
	ID3D9NvrExtBuffer* ubo = self.ExtUniforms(self.extUniforms, &c, sizeof(c));
	if (!ubo) return false;
	if (!self.ExtDrawUbo(AmbientLightEffect::ExtPrepare, &self.prepSurface, 1, prepareTextures, 0, reducedRect, ubo)) return false;
	for (UINT p = 0; p < 2; ++p) {
		IDirect3DSurface9* tgt = (p == 0) ? self.bufferSurface[1] : self.prepSurface;
		IDirect3DBaseTexture9* src = (p == 0) ? (IDirect3DBaseTexture9*)self.prepTexture : (IDirect3DBaseTexture9*)self.bufferTexture[1];
		if (!self.ExtDrawUbo(AmbientLightEffect::ExtSmooth, &tgt, 1, &src, p, reducedRect, ubo)) return false;
	}
	return true;
}

IDirect3DBaseTexture9* AmbientLightEffect::BlueNoiseTexture() {
	return TheTextureManager ? TheTextureManager->GetFileTexture("Data\\Textures\\Effects\\bluenoise256.dds", TextureRecord::TextureRecordType::PlanarBuffer) : nullptr;
}

bool AmbientLightEffect::ExtOn() const {
	return !ExtFailed && DxvkCompute::PassesOnRect();
}

bool AmbientLightEffect::RenderGridExt(bool sun, bool screen, bool fine, bool walls, bool colour, const D3DXVECTOR4& origin, const D3DXVECTOR4& data,
	const D3DXVECTOR4& light, const D3DXVECTOR4& shift, int& outAccum) {
	if (!ExtOn()) return false;
	if (DxvkCompute::KeptOnD3D9(ALExtShaders[ExtInject].Spv) || DxvkCompute::KeptOnD3D9(ALExtShaders[ExtPropagate].Spv)) return false;
	if (screen && DxvkCompute::KeptOnD3D9(ALExtShaders[ExtScreen].Spv)) return false;
	ID3D9NvrExtSampler* samplers[3] = { DxvkCompute::PointClamp(), DxvkCompute::LinearClamp(), DxvkCompute::PointWrap() };
	if (!samplers[0] || !samplers[1] || !samplers[2]) return false;

	auto ensurePass = [&](ExtShader shader, UINT targetCount) -> ID3D9NvrExtPipeline* {
		ExtPass& pass = extPasses[shader][targetCount - 1];
		if (!pass.Tried) {
			pass.Tried = true;
			const ALExtShader& info = ALExtShaders[shader];
			NVR_EXT_BINDING_DESC bindings[16 + 4] = {};
			for (UINT i = 0; i < info.Textures; i++) bindings[i] = { 1, i, NVR_EXT_BIND_SAMPLED_IMAGE, i, NVR_EXT_VIEW_2D, FALSE, 0 };
			bindings[info.Textures] = { 2, 0, NVR_EXT_BIND_UNIFORM_BUFFER, 0, NVR_EXT_VIEW_2D, FALSE, 0 };
			for (UINT s = 0; s < 3; s++) bindings[info.Textures + 1 + s] = { 0, 0, NVR_EXT_BIND_SAMPLER, s, NVR_EXT_VIEW_2D, FALSE, 16 + 4 * s };
			pass.Pipeline = DxvkCompute::CreateGraphicsPipeline(info.Spv, bindings, info.Textures + 4, sizeof(ALExtPush), true, targetCount);
		}
		return pass.Pipeline;
	};

	const UINT injectTargets = colour ? 4u : 2u;
	const UINT screenTargets = walls ? 3u : 2u;
	ID3D9NvrExtPipeline* screenPipe = screen ? ensurePass(ExtScreen, screenTargets) : nullptr;
	ID3D9NvrExtPipeline* injectPipe = ensurePass(ExtInject, injectTargets);
	ID3D9NvrExtPipeline* propagatePipe = ensurePass(ExtPropagate, injectTargets);
	if ((screen && !screenPipe) || !injectPipe || !propagatePipe) return false;

	IDirect3DBaseTexture9* depthTex = nullptr;
	IDirect3DBaseTexture9* normalsTex = nullptr;
	if (screen) {
		depthTex = ExtFileTexture("TESR_DepthBuffer");
		normalsTex = ExtFileTexture("TESR_NormalsBuffer");
		if (!depthTex || !normalsTex || !TheTextureManager->RenderedTexture) return false;
	}
	IDirect3DBaseTexture9* standIn = ExtFileTexture("TESR_DepthBuffer");
	if (!standIn) standIn = TheTextureManager->DepthTexture ? (IDirect3DBaseTexture9*)TheTextureManager->DepthTexture : gridGeometry;
	if (!standIn) return false;

	const NiPoint3 camera = WorldSceneGraph->camera->m_worldTransform.pos;
	const bool wallsKeep = walls;
	const bool wallsRead = walls && (screen ? wallsKeep : (gridScreenValid && gridWallsValid));

	// Pack ALExtConstants once directly (zero D3DX Effect->Set/Get calls across all grid steps).
	static_assert(_countof(ALExtMatrices) == 6 && _countof(ALExtVectors) == 30 && _countof(ALExtArrays) == 2 && _countof(ALExtTailVectors) == 3, "ALExtConstants layout");
	ALExtConstants constants = {};
	constants.matrices[0] = TheRenderManager->projMatrix;
	constants.matrices[1] = TheRenderManager->InvProjMatrix;
	constants.matrices[2] = TheRenderManager->viewMatrix;
	constants.matrices[4] = gridSunToGrid;
	constants.matrices[5] = gridToSun;
	constants.vectors[2] = TheShaderManager->ShaderConst.ReciprocalResolution;	// TESR_ReciprocalResolution
	constants.vectors[14] = TheShaderManager->ShaderConst.SunDir;				// TESR_SunDirection
	constants.vectors[17] = TheRenderManager->DepthConstants;					// TESR_DepthConstants
	constants.vectors[18] = TheRenderManager->CameraData;						// TESR_CameraData (farZ for ScreenInject readDepthLod)
	constants.vectors[21] = origin;												// NVR_GridOrigin
	constants.vectors[22] = D3DXVECTOR4(fine ? (float)(gridPendingOrigin1[0] - camera.x) : 0.0f,
		fine ? (float)(gridPendingOrigin1[1] - camera.y) : 0.0f,
		fine ? (float)(gridPendingOrigin1[2] - camera.z) : 0.0f,
		fine ? gridCell / 4.0f : 0.0f);										// NVR_GridOrigin1
	constants.vectors[23] = data;												// NVR_GridData
	constants.vectors[24] = light;												// NVR_GridLight
	constants.vectors[25] = D3DXVECTOR4(0.0f, gridBlocking, sun ? 1.0f : 0.0f, screen ? 1.0f : 0.0f);	// NVR_GridStep (.x via pc.variant; screen sets gridScreenValid before Inject)
	constants.vectors[26] = shift;												// NVR_GridShift
	constants.vectors[27] = D3DXVECTOR4(gridScreenStrength, 0.0f, 0.0f, 0.0f);	// NVR_GridScreen
	constants.vectors[28] = D3DXVECTOR4(wallsKeep ? 1.0f : 0.0f, wallsRead ? 1.0f : 0.0f, (wallsKeep && gridWallsValid) ? 1.0f : 0.0f, 0.0f);	// NVR_GridWalls

	int lampCount = 0;
	if (!sun && wallsRead && gridLamps > 0.0f) lampCount = FillGridLamps(constants.arrays[0], constants.arrays[1]);
	constants.vectors[29] = D3DXVECTOR4((float)lampCount, (!sun && wallsRead) ? gridLamps : 0.0f, (!sun && wallsRead) ? gridBlocking : 0.0f, 0.0f);
	constants.tailVectors[0] = RenderRect::Active()
		? D3DXVECTOR4(RenderRect::ScaleX, RenderRect::ScaleY, 1.0f / RenderRect::ScaleX, 1.0f / RenderRect::ScaleY)
		: D3DXVECTOR4(1.0f, 1.0f, 1.0f, 1.0f);

	static bool lampsLogged = false;
	if (lampCount > 0 && !lampsLogged) {
		lampsLogged = true;
		Logger::Log("UNOFFICIAL AmbientLight: light grid lamps: %d lamps light the grid (GridLamps %.1f).", lampCount, gridLamps);
	}

	ID3D9NvrExtBuffer* uniforms = ExtUniforms(extUniforms, &constants, sizeof(constants));
	if (!uniforms) return false;

	auto bindAndDraw = [&](ID3D9NvrExtPipeline* pipeline, ExtShader shader, IDirect3DSurface9* const* targets, UINT targetCount,
		IDirect3DBaseTexture9* const* textures, UINT variant, LONG vpWidth) -> bool {
		const ALExtShader& info = ALExtShaders[shader];
		NVR_EXT_RESOURCE_BINDING resources[16 + 4] = {};
		for (UINT i = 0; i < info.Textures; i++) {
			IDirect3DBaseTexture9* tex = textures[i];
			if (!tex && (info.Optional & (1u << i))) tex = standIn;
			if (!tex) return false;
			resources[i] = { i, NVR_EXT_BIND_SAMPLED_IMAGE, tex, 0, 0, 0, FALSE };
		}
		UINT count = info.Textures;
		resources[count++] = { 0, NVR_EXT_BIND_UNIFORM_BUFFER, uniforms, 0, 0, 0, FALSE };
		for (UINT s = 0; s < 3; s++) resources[count++] = { s, NVR_EXT_BIND_SAMPLER, samplers[s], 0, 0, 0, FALSE };
		ALExtPush push = {};
		// Keep full atlas UV mapping (256x128) while clamping raster viewport width to 128 when !fine.
		push.frame = D3DXVECTOR4(1.0f / (float)GridAtlasWidth, 1.0f / (float)GridAtlasSize,
			(1.0f / (float)TheRenderManager->width) * 0.5f, (1.0f / (float)TheRenderManager->height) * 0.5f);
		push.variant = variant;
		RECT viewport = { 0, 0, vpWidth, (LONG)GridAtlasSize };
		return ExtDrawTo(pipeline, targets, targetCount, resources, count, &push, sizeof(push), &viewport, ExtUv::TexelCentre);
	};

	if (screen) {
		const int read = gridScreenIndex, write = gridScreenIndex ^ 1;
		IDirect3DSurface9* screenTgt[] = { gridScreenSurface[write], gridScreenColorSurface[write], wallsKeep ? gridScreenWallsSurface[write] : nullptr };
		IDirect3DBaseTexture9* screenTex[] = { gridScreen[read], gridScreenColor[read], wallsKeep && gridWallsValid ? gridScreenWalls[read] : nullptr,
			depthTex, normalsTex, TheTextureManager->RenderedTexture };
		if (!bindAndDraw(screenPipe, ExtScreen, screenTgt, screenTargets, screenTex, 0, (LONG)GridAtlasSize)) return false;
		gridScreenIndex = write;
		gridScreenValid = true;
		gridWallsValid = wallsKeep;
		for (int i = 0; i < 3; i++) gridScreenOrigin[i] = gridPendingOrigin[i];
	}

	const LONG atlasW = fine ? (LONG)GridAtlasWidth : (LONG)GridAtlasSize;
	int wave = 0, accum = 0;
	for (int step = 0; step <= gridSteps; step++) {
		const int writeWave = step == 0 ? 0 : wave ^ 1, writeAccum = step == 0 ? 0 : accum ^ 1;
		IDirect3DSurface9* extTargets[] = { gridWaveSurface[writeWave], step == 0 ? gridGeometrySurface : gridAccumSurface[writeAccum],
			colour ? gridWaveColorSurface[writeWave] : nullptr, colour ? gridAccumColorSurface[writeAccum] : nullptr };
		if (step == 0) {
			const bool screenIn = screen && gridScreenValid;
			IDirect3DBaseTexture9* injectTextures[] = { sun ? gridSunTexture : nullptr, sun && gridColorReady && gridSunHasColor ? gridSunColorTexture : nullptr,
				screenIn ? gridScreen[gridScreenIndex] : nullptr, screenIn ? gridScreenColor[gridScreenIndex] : nullptr,
				wallsRead ? gridScreenWalls[gridScreenIndex] : nullptr };
			if (!bindAndDraw(injectPipe, ExtInject, extTargets, injectTargets, injectTextures, 0, atlasW)) return false;
		} else {
			IDirect3DBaseTexture9* spreadTextures[] = { gridGeometry, gridWave[wave], gridAccum[accum],
				colour ? gridWaveColor[wave] : nullptr, colour ? gridAccumColor[accum] : nullptr };
			if (!bindAndDraw(propagatePipe, ExtPropagate, extTargets, injectTargets, spreadTextures, step == 1 ? 1u : 0u, atlasW)) return false;
		}
		wave = writeWave;
		accum = writeAccum;
	}
	outAccum = accum;
	if (++ExtFrames == 1) Logger::Log("UNOFFICIAL Vegas Shaders DXVK: %s runs as Vulkan passes.", Name);
	return true;
}

// Pure-Vulkan pass draw using pre-uploaded direct std140 UBO (zero D3DX handle readbacks).
bool AmbientLightEffect::ExtDrawUbo(ExtShader Shader, IDirect3DSurface9* const* Targets, UINT TargetCount, IDirect3DBaseTexture9* const* Textures, UINT Variant, const D3DVIEWPORT9& Viewport, ID3D9NvrExtBuffer* Uniforms) {
	if (!ExtOn() || !Uniforms || Shader >= ExtShaderCount || !TargetCount || TargetCount > NVR_EXT_MAX_TARGETS || Viewport.X || Viewport.Y || !Viewport.Width || !Viewport.Height) return false;
	const ALExtShader& info = ALExtShaders[Shader];
	ExtPass& pass = extPasses[Shader][TargetCount - 1];
	if (!pass.Tried) {
		pass.Tried = true;
		NVR_EXT_BINDING_DESC bindings[24 + 4] = {};
		for (UINT i = 0; i < info.Textures; i++) bindings[i] = { 1, i, NVR_EXT_BIND_SAMPLED_IMAGE, i, NVR_EXT_VIEW_2D, FALSE, 0 };
		bindings[info.Textures] = { 2, 0, NVR_EXT_BIND_UNIFORM_BUFFER, 0, NVR_EXT_VIEW_2D, FALSE, 0 };
		for (UINT s = 0; s < 3; s++) bindings[info.Textures + 1 + s] = { 0, 0, NVR_EXT_BIND_SAMPLER, s, NVR_EXT_VIEW_2D, FALSE, 16 + 4 * s };
		pass.Pipeline = DxvkCompute::CreateGraphicsPipeline(info.Spv, bindings, info.Textures + 4, info.Gi ? sizeof(ALExtPushGI) : sizeof(ALExtPush), true, TargetCount);
	}
	ID3D9NvrExtSampler* samplers[3] = { DxvkCompute::PointClamp(), DxvkCompute::LinearClamp(), DxvkCompute::PointWrap() };
	if (!pass.Pipeline || !samplers[0] || !samplers[1] || !samplers[2]) return false;

	NVR_EXT_RESOURCE_BINDING resources[24 + 4] = {};
	IDirect3DBaseTexture9* standIn = ExtFileTexture("TESR_DepthBuffer");
	for (UINT i = 0; i < info.Textures; i++) {
		IDirect3DBaseTexture9* texture = Textures[i];
		if (!texture && (info.Optional & (1u << i))) texture = standIn;
		if (!texture) return false;
		resources[i] = { i, NVR_EXT_BIND_SAMPLED_IMAGE, texture, 0, 0, 0, FALSE };
	}
	UINT count = info.Textures;
	resources[count++] = { 0, NVR_EXT_BIND_UNIFORM_BUFFER, Uniforms, 0, 0, 0, FALSE };
	for (UINT s = 0; s < 3; s++) resources[count++] = { s, NVR_EXT_BIND_SAMPLER, samplers[s], 0, 0, 0, FALSE };

	ALExtPushGI push = {};
	push.base.frame = D3DXVECTOR4(1.0f / Viewport.Width, 1.0f / Viewport.Height,
		(1.0f / (float)TheRenderManager->width) * 0.5f, (1.0f / (float)TheRenderManager->height) * 0.5f);
	push.base.variant = Variant;
	if (info.Gi) push.gi = D3DXVECTOR4(giThickness, 0.0f, giStrength, giThinOcclusion ? 1.0f : 0.0f);
	RECT viewport = { 0, 0, (LONG)Viewport.Width, (LONG)Viewport.Height };
	if (!ExtDrawTo(pass.Pipeline, Targets, TargetCount, resources, count, &push, info.Gi ? sizeof(ALExtPushGI) : sizeof(ALExtPush), &viewport, ExtUv::TexelCentre)) return false;
	if (++ExtFrames == 1) Logger::Log("UNOFFICIAL Vegas Shaders DXVK: %s runs as pure-Vulkan direct-UBO passes.", Name);
	return true;
}

// UNOFFICIAL 2026-10-27 (NVR DXVK, deep/fork2-ssgi) ComputeGI: see AmbientLight.h and src\hlsl\NewVegas\Compute\AmbientLightEstimate.frag.
namespace {
	const char* const GIShaderFiles[] = { "AmbientLightGILight", "AmbientLightEstimate-gi0", "AmbientLightEstimate-gi1", "AmbientLightEstimate-gi2",
		"AmbientLightGIAccumulate", "AmbientLightApply-gi" };
}

// Whether ComputeGI runs this frame; the reason it does not is logged once per change. Makes the light texture the first time.
bool AmbientLightEffect::GIActive() {
	int state = 0;
	if (!computeGI) state = 0;
	else if (giFailed) state = 1;
	else if (!DxvkCompute::Available()) state = 2;
	else if (!ExtOn()) state = 3;
	else {
		if (giFiles < 0) {
			giFiles = 1;
			for (const char* file : GIShaderFiles) if (!DxvkCompute::HasSpirv(file)) {
				Logger::Log("UNOFFICIAL AmbientLight: ComputeGI needs %sCompute\\%s.spv (not installed).", Paths::ShaderRootShort(), file);
				giFiles = 0;
			}
		}
		if (giFiles && !giLightTried) {
			giLightTried = true;
			const int aoDiv = TheSettingManager->SettingsMain.Main.AOLowRes ? 4 : 2;
			int width = fullResBuffers ? (int)TheRenderManager->width : MaxQuality::Reduced(TheRenderManager->width, aoDiv);	// the prep's size (EnsureBuffers; 2026-11-01 LowScaleFullRes)
			int height = fullResBuffers ? (int)TheRenderManager->height : MaxQuality::Reduced(TheRenderManager->height, aoDiv);
			// (2026-12-09 audit) the prep's real size: it was made with the AOLowRes of its own time, which a live toggle may have changed
			D3DSURFACE_DESC prepDesc = {};
			if (prepSurface && SUCCEEDED(prepSurface->GetDesc(&prepDesc))) { width = (int)prepDesc.Width; height = (int)prepDesc.Height; }
			TheTextureManager->InitTexture("NVR_AmbientLightGILight", &giLightTexture, &giLightSurface, width, height, D3DFMT_A8R8G8B8);
			if (!giLightTexture || !giLightSurface) {
				Logger::Log("UNOFFICIAL AmbientLight: ComputeGI's light texture could not be made; off for this session.");
				giFailed = true;
			}
		}
		state = giFailed ? 1 : giFiles ? 5 : 4;
	}
	if (state != giReported) {
		giReported = state;
		static const char* const says[] = { nullptr, "off for this session (it failed: see above); the usual passes run",
			"needs the Vegas Shaders DXVK fork (the fork's d3d9.dll): nothing changes", "needs [Main.Main.Performance] NvrDxvkPasses on (AmbientLight's passes as Vulkan passes): nothing changes",
			"shader files missing (see above): nothing changes", "on (Estimate with a visibility bitmask: one bounce of screen light)" };
		if (says[state]) Logger::Log("UNOFFICIAL AmbientLight: ComputeGI %s.", says[state]);
	}
	return state == 5;
}

void AmbientLightEffect::Render(IDirect3DDevice9* Device, IDirect3DSurface9* RenderTarget,
	IDirect3DSurface9* RenderedSurface, UINT techniqueIndex, bool ClearRenderTarget,
	IDirect3DSurface9* SourceBuffer) {
	if (RtAmbient::InteriorNow == TheShaderManager->GameState.isExterior) {
		RtAmbient::InteriorNow = !TheShaderManager->GameState.isExterior;
		RtAmbient::UpdateSettings();
	}
	if (!ShouldRender()) { EffectStatus::Note(StatusSlot, Name, EffectStatus::ShouldRenderFalse); renderTime = 0; historyValid = false; return; }
	EnsureBuffers();
	// UNOFFICIAL 2026-10-18 (ambfix): the scene's own light (the cell's ambient and directional colours indoors, the sky's ambient and
	// the sun's colour outdoors), logged when it changes: the apply's tint is judged against it.
	{
		D3DXVECTOR4 ambient = TheShaderManager->ShaderConst.sunAmbient, direct = TheShaderManager->ShaderConst.sunColor;
		const bool interior = !TheShaderManager->GameState.isExterior && Player && Player->parentCell && Player->parentCell->IsInterior() && Player->parentCell->lighting;
		UInt32 inherit = 0;
		TESObjectCELL::LightingData* fromTemplate = nullptr;
		if (interior) {
			TESObjectCELL* cell = Player->parentCell;
			ambient = cell->lighting->ambient.toD3DXVECTOR4(); direct = cell->lighting->directional.toD3DXVECTOR4();
			// UNOFFICIAL 2026-10-18 (ambfix2): a cell with a lighting template takes the fields its inherit flags name (LNAM: 1 ambient,
			// 2 directional) from the template (BGSLightingTemplate: TESForm, then the same data as XCLL). The cell's own values are
			// then placeholders: Rivet City's hangar (RCHangar, TTW) has ambient 0 0 0 and inherits RCUpperDecksTemplate's 44 48 62
			// (P81 read the placeholders: a 4 x too dark, yellow scene light, so every surface counted as lamp-lit and the bounce came
			// out strong and blue). The flags follow the template pointer (TESObjectCELL 0xDC; the Xbox 360 debug build's type
			// records name them pLightingTemplate / iLightingTemplateInheritanceFlags, 184 / 188 there). Part of InteriorBalance.
			inherit = cell->unk0DC;
			if (cell->lightingTemplate && interiorBalance) fromTemplate = (TESObjectCELL::LightingData*)((char*)cell->lightingTemplate + sizeof(TESForm));
			if (fromTemplate && (inherit & 1)) ambient = fromTemplate->ambient.toD3DXVECTOR4();
			if (fromTemplate && (inherit & 2)) direct = fromTemplate->directional.toD3DXVECTOR4();
		}
		// 2026-10-19 (a P81 tester's log: ~12000 of these lines in 30 minutes): outdoors the sky's colours drift a little every
		// frame, so 'when it changes' was every frame. Now: on an indoor/outdoor switch, or a change of more than 0.02 in a channel,
		// at most 200 lines a session.
		static D3DXVECTOR4 loggedAmbient(-1.0f, -1.0f, -1.0f, -1.0f), loggedDirect(-1.0f, -1.0f, -1.0f, -1.0f);
		static bool loggedInterior = false;
		static UInt32 loggedLines = 0;
		auto moved = [](const D3DXVECTOR4& a, const D3DXVECTOR4& b) {
			return fabsf(a.x - b.x) > 0.02f || fabsf(a.y - b.y) > 0.02f || fabsf(a.z - b.z) > 0.02f;
		};
		if (loggedLines < 200 && (interior != loggedInterior || moved(ambient, loggedAmbient) || moved(direct, loggedDirect))) {
			loggedAmbient = ambient; loggedDirect = direct; loggedInterior = interior;
			if (++loggedLines == 200) Logger::Log("UNOFFICIAL AmbientLight: scene light lines stop here (200 this session)");
			Logger::Log("UNOFFICIAL AmbientLight: scene light (%s): ambient %.4f %.4f %.4f, %s %.4f %.4f %.4f", interior ? "cell" : "sky",
				ambient.x, ambient.y, ambient.z, interior ? "directional" : "sun", direct.x, direct.y, direct.z);
			if (interior) {
				TESObjectCELL::LightingData* own = Player->parentCell->lighting;
				Logger::Log("UNOFFICIAL AmbientLight: cell lighting: own ambient %u %u %u directional %u %u %u fog near %.1f, inherit flags 0x%X, template %s%s",
					own->ambient.r, own->ambient.g, own->ambient.b, own->directional.r, own->directional.g, own->directional.b, own->fogNear, inherit,
					Player->parentCell->lightingTemplate ? "yes" : "none", Player->parentCell->lightingTemplate && !fromTemplate ? " (not used: InteriorBalance off)" : "");
				if (fromTemplate) Logger::Log("UNOFFICIAL AmbientLight: template lighting: ambient %u %u %u directional %u %u %u fog near %.1f",
					fromTemplate->ambient.r, fromTemplate->ambient.g, fromTemplate->ambient.b, fromTemplate->directional.r, fromTemplate->directional.g,
					fromTemplate->directional.b, fromTemplate->fogNear);
			}
		}
		// The light every surface gets (linear, on a white surface): the ambient, indoors plus half the cell's directional light.
		auto linear = [](float c) { c = (std::max)(c, 0.0f); return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f); };
		const float half = interior ? 0.5f : 0.0f;
		sceneLight = D3DXVECTOR4(linear(ambient.x + half * direct.x), linear(ambient.y + half * direct.y), linear(ambient.z + half * direct.z), 1.0f);
	}
	IDirect3DTexture9* scene = TheTextureManager->RenderedTexture;
	D3DVIEWPORT9 original = {};
	D3DSURFACE_DESC half = {};
	if (!ExtOn() || !scene || !prepTexture || !prepSurface || !bufferTexture[0] || !bufferTexture[1] || !bufferSurface[0] ||
		!bufferSurface[1] || !bentTexture || !bentSurface || !historyTexture[0] || !historyTexture[1] || !historySurface[0] || !historySurface[1] ||
		!occlusionHistory[0] || !occlusionHistory[1] || !occlusionHistorySurface[0] || !occlusionHistorySurface[1] ||
		FAILED(Device->GetViewport(&original)) || FAILED(bufferSurface[0]->GetDesc(&half))) {
		static bool reported = false;
		if (!reported) Logger::Log("UNOFFICIAL AmbientLight: buffers or DXVK Vulkan passes unavailable, effect skipped.");
		reported = true;
		EffectStatus::Note(StatusSlot, Name, EffectStatus::Skipped, "buffers or Vulkan passes unavailable");
		historyValid = false;
		prepared = false;
		renderTime = 0;
		return;
	}
	RenderRect::WholeViewport(Device, original);	// UNOFFICIAL 2026-10-27 RenderScale v2: the layout is for the whole target
	// Unified Skylighting: outdoors with SkyMode > 0, Apply reads our half-res sky visibility target.
	IDirect3DTexture9* skyVisTexture = nullptr;
	if (SkyV2Active()) {
		IDirect3DTexture9* written = SkyTexture();
		D3DSURFACE_DESC skyDesc = {};
		if (written && SUCCEEDED(written->GetLevelDesc(0, &skyDesc)) && skyDesc.Width == half.Width && skyDesc.Height == half.Height) {
			skyVisTexture = written;
		}
		static int reported = -1;
		if ((skyVisTexture ? 1 : 0) != reported) {
			reported = skyVisTexture ? 1 : 0;
			Logger::Log("UNOFFICIAL AmbientLight: Skylighting %s.", skyVisTexture ? "applied (sky visibility target bound)" :
				"NOT applied (no sky target this frame)");
		}
	}
	auto timer = TimeLogger();
	FrameChain& chain = TheShaderManager->Chain;
	const bool chained = chain.Owns(RenderTarget, RenderedSurface);
	IDirect3DSurface9* finalTarget = chained ? chain.Output() : RenderTarget;
	D3DVIEWPORT9 reduced = original;
	reduced.Width = half.Width;
	reduced.Height = half.Height;
	D3DVIEWPORT9 reducedRect = reduced;
	if (RenderRect::Active()) {
		reducedRect.Width = RenderRect::Width(half.Width);
		reducedRect.Height = RenderRect::Height(half.Height);
	}
	D3DXVECTOR4 layout((float)half.Width / original.Width, (float)half.Height / original.Height, 1.0f / half.Width, 1.0f / half.Height);
	IDirect3DSurface9* depthSurface = nullptr;
	Device->GetDepthStencilSurface(&depthSurface);
	if (!ReShadeIntegration::KeepDepthBoundFor(Device)) Device->SetDepthStencilSurface(nullptr);

	// Effective GI strength for this space & time of day
	const float dayBlend = std::clamp(TheShaderManager->GameState.transitionCurve, 0.0f, 1.0f);
	const float curGiStrength = TheShaderManager->GameState.isExterior
		? std::lerp(giStrengthNight, giStrengthExterior, dayBlend)
		: giStrengthInterior;
	giStrength = curGiStrength;
	IDirect3DTexture9* rtGI = (giMode == 4 && RtAmbient::GIReady()) ? RtGI() : nullptr;
	const bool wantGrid = (giMode == 2 || giMode == 3) || (giMode == 4 && !rtGI);
	gridBounce = wantGrid ? (curGiStrength * 5.0f) : 0.0f;

	// Light grid: inject and spread when the sun map was drawn this frame (outdoors) or screen memory is due (indoors/night).
	const bool gridOn = gridBounce > 0.0f;
	if (gridOn) {
		EnsureGridBuffers();
		const bool buffers = gridWaveSurface[0] && gridWaveSurface[1] && gridAccumSurface[0] && gridAccumSurface[1] && gridGeometrySurface;
		if (buffers) {
			if (gridSunActive) { if (gridSunFresh || gridSunPropagateDue) RenderGrid(Device, true, false); }
			else if (GridMoveOrDue(false)) RenderGrid(Device, false, true);
		}
		gridSunFresh = false;
		gridSunPropagateDue = false;
		gridSunActive = false;
	}
	// ComputeGI (SSGI) / RT GI bounce strength in TESR_AmbientLightData.z
	const bool giOn = GIActive();
	bool giLightReady = false;
	giDrawn = false;
	Constants.Data.z = giOn ? curGiStrength : rtGI ? curGiStrength : 0.0f;
	if (Constants.Data2.w > 13.5f && rtGI) Constants.Data.z = 1.0f;
	IDirect3DTexture9* giDebugTexture = nullptr;
	if (Constants.Data2.w > 13.5f && rtGI) {
		IDirect3DTexture9* clean = Constants.Data2.w > 14.5f ? RtDenoisedGI(Device) : nullptr;
		giDebugTexture = clean ? clean : rtGI;
	}

	const bool gridUse = gridOn && gridValid;
	D3DXVECTOR4 gridData(gridUse ? gridBounce : 0.0f, gridSpread, gridSunTexel, gridUse && gridColorValid ? 1.0f : 0.0f);
	D3DXVECTOR4 gridOriginVec(0.0f, 0.0f, 0.0f, 0.0f);
	D3DXVECTOR4 gridOrigin1Vec(0.0f, 0.0f, 0.0f, 0.0f);
	if (gridUse) {
		const NiPoint3 camera = WorldSceneGraph->camera->m_worldTransform.pos;
		gridOriginVec = D3DXVECTOR4((float)(gridOrigin[0] - camera.x), (float)(gridOrigin[1] - camera.y), (float)(gridOrigin[2] - camera.z), gridCell);
		if (gridFineValid) {
			gridOrigin1Vec = D3DXVECTOR4((float)(gridOrigin1[0] - camera.x), (float)(gridOrigin1[1] - camera.y), (float)(gridOrigin1[2] - camera.z), gridCell / 4.0f);
		}
	}

	// Indoor balance & AmbientReplace
	const bool interiorMode = interiorBalance && !TheShaderManager->GameState.isExterior && statsSurface && balanceSurface[0] && balanceSurface[1];
	const bool balanceRuns = interiorMode && gridUse;
	if (!balanceRuns || TheShaderManager->GameState.isCellChanged) balanceValid = false;
	const int balanceRead = balanceIndex, balanceWrite = balanceIndex ^ 1;
	float roomShareScaleOffset = 0.0f;
	D3DXVECTOR4 interiorData(0.0f, 0.0f, 0.0f, 0.0f);
	{
		float exteriorShare = 0.0f;
		const bool replace = AmbientReplaceActive() && rtGI != nullptr && !interiorMode;
		if ((exteriorBalance || replace) && !interiorMode && TheShaderManager->GameState.isExterior) {
			const PBRShaders* pbr = TheShaderManager->Shaders.PBR;
			const bool realAlbedo = albedoBuffer && CapturedNormals::AlbedoData.x > 0.5f && CapturedNormals::AlbedoTexture != nullptr;
			exteriorShare = realAlbedo && pbr && pbr->Constants.LinearScales.y > 0.0f ? (std::min)(pbr->Constants.LinearScales.y, 4.0f) : 1.0f;
		}
		const bool replaceRoom = interiorMode && ambientReplaceInterior > 0.0f && rtGI != nullptr;
		const float roomTake = replaceRoom ? ambientReplaceInterior * (1.0f - ambientFloorInterior) : 0.0f;
		{
			const PBRShaders* pbrRoom = TheShaderManager->Shaders.PBR;
			const bool realAlbedoRoom = albedoBuffer && CapturedNormals::AlbedoData.x > 0.5f && CapturedNormals::AlbedoTexture != nullptr;
			const float roomShare = (interiorMode && realAlbedoRoom && pbrRoom && pbrRoom->Constants.LinearScales.y > 0.0f)
				? (std::min)(pbrRoom->Constants.LinearScales.y, 4.0f) : 1.0f;
			roomShareScaleOffset = 1.0f - roomShare;
			if (replaceRoom || roomShareSet) {
				static int roomLines = 0;
				if (replaceRoom != roomShareSet && roomLines < 40 && ++roomLines) Logger::Log(replaceRoom ? "UNOFFICIAL AmbientLight: AmbientReplaceInterior running: %.2f of the room's ambient share is taken out (floor %.2f), "
					"the occlusion darkens what stays, the RT bounce puts light back (ambient scale %.3f, %s)." : "UNOFFICIAL AmbientLight: AmbientReplaceInterior stopped "
					"(outdoors, the key 0, InteriorBalance off or no RT bounce this frame).", ambientReplaceInterior, ambientFloorInterior, roomShare, realAlbedoRoom ? "albedo buffer" : "guessed surface colour");
				roomShareSet = replaceRoom;
			}
		}
		interiorData = D3DXVECTOR4(interiorMode ? 1.0f + roomTake : 0.0f, interiorMode ? (balanceValid ? 1.0f : 0.0f) : (replace ? AmbientReplaceNow() : 0.0f),
			interiorMode ? interiorBounceShare : AmbientFloorNow(), interiorMode ? 0.9f : exteriorShare);
	}

	{
		const D3DXVECTOR2 jitter = TheShaderManager->Effects.TAA ? TheShaderManager->Effects.TAA->DepthJitterUV() : D3DXVECTOR2(0.0f, 0.0f);
		jitterDelta = temporalJitterFix ? jitter - lastDepthJitter : D3DXVECTOR2(0.0f, 0.0f);
		lastDepthJitter = jitter;
	}
	D3DXVECTOR4 edges((float)normalSmoothing, horizonBias * (3.14159265f / 180.0f), normalSmoothingWorld, jitterDelta.y);
	D3DXVECTOR4 reach(minReach ? 1.0f : 0.0f, minReachTexels, albedoFallbackCap, RtAmbient::Current.RtFarFade ? 1.0f : 0.0f);

	const bool shadow = foldShadow;
	const bool albedoNeeded = multiBounceAO || gridOn || giOn || rtGI != nullptr || interiorMode
		|| (TheShaderManager->GameState.isExterior && exteriorBalance)
		|| AmbientReplaceActive() || Constants.Data2.w > 0.5f;
	const bool albedoOn = albedoBuffer && albedoNeeded && CapturedNormals::AlbedoData.x > 0.5f && CapturedNormals::AlbedoTexture != nullptr;
	// Direct G-buffer albedo + material binding (inline metal-split in GLSL; eliminates full-res FdIndirect::ALAlbedo D3D9 pass).
	IDirect3DBaseTexture9* const albedoTexture = albedoOn ? (IDirect3DBaseTexture9*)CapturedNormals::AlbedoTexture : nullptr;
	IDirect3DBaseTexture9* const materialTexture = (CapturedNormals::MaterialData.x > 0.5f && CapturedNormals::MaterialTexture)
		? (IDirect3DBaseTexture9*)CapturedNormals::MaterialTexture : nullptr;
	float albedoMetalGain = 0.0f;
	if (albedoOn && materialTexture && FdIndirect::ALAlbedoOn()) {
		albedoMetalGain = TheSettingManager->GetSettingF("Main.Main.Quality", "DeferredALAlbedoGain");
		albedoMetalGain = albedoMetalGain < 0.25f ? 0.25f : albedoMetalGain > 3.0f ? 3.0f : albedoMetalGain;
	}
	IDirect3DBaseTexture9* const rawNormals = ExtFileTexture("TESR_NormalsBuffer");
	IDirect3DBaseTexture9* const shadingNormals = ((gridOn || giOn || rtGI != nullptr) && FdIndirect::BumpedNormalsOn())
		? FdIndirect::ShadingNormals(Device, rawNormals, ExtFileTexture("TESR_DepthBuffer"))
		: nullptr;
	const bool bumpedGrid = shadingNormals && shadingNormals != rawNormals;
	D3DXVECTOR4 bump(bumpedGrid ? 1.0f : 0.0f, roomShareScaleOffset, multiBounceAO ? 1.0f : 0.0f, albedoMetalGain);
	if (albedoOn && !albedoLogged) {
		albedoLogged = true;
		Logger::Log("UNOFFICIAL AmbientLight: AlbedoBuffer on: the bounce takes the surfaces' own colour from TESR_AlbedoBuffer where written (elsewhere, grass for one, the guessed colour capped at %.2f: AlbedoFallbackCap)", albedoFallbackCap > 0.0f ? albedoFallbackCap : 0.6f);
	}
	D3DXVECTOR4 flags(shadow ? 1.0f : 0.0f, noEdgeOutline ? 1.0f : 0.0f, albedoOn ? 1.0f : 0.0f, edgeReject ? 1.0f : 0.0f);

	IDirect3DTexture9* sunFar = shadow && TheShaderManager->Effects.SunFar ? TheShaderManager->Effects.SunFar->FactorTexture() : nullptr;
	D3DXVECTOR4 sunFarFlags(sunFar ? 1.0f : 0.0f, minReach ? 1.0f : 0.0f, minReachTexels, RtAmbient::Current.RtFarFade ? 1.0f : 0.0f);

	// Temporal history validity
	const double now = TheFrameRateManager->Time;
	static bool lastRect = false;
	const bool rectSame = RenderRect::Active() == lastRect && !RenderRect::ScaleChanged();
	lastRect = RenderRect::Active();
	const bool sharedNoise = TemporalBackbone::Shared();
	{
		static bool placeKnown = false, lastExterior = false;
		static const void* lastWorld = nullptr;
		const bool exteriorNow = TheShaderManager->GameState.isExterior;
		const void* worldNow = exteriorNow && Player ? (const void*)Player->GetWorldSpace() : nullptr;
		if (placeKnown && (exteriorNow != lastExterior || worldNow != lastWorld)) historyValid = false;
		placeKnown = true; lastExterior = exteriorNow; lastWorld = worldNow;
	}
	const bool continuous = historyValid && rectSame && now - lastTime >= 0.0 && now - lastTime < 0.5 && !TheShaderManager->GameState.isCameraCut &&
		(!sharedNoise || TemporalBackbone::HistoryValid());
	FlickerWatch::Flags |= FlickerWatch::kALRendered | (continuous ? FlickerWatch::kALHistory : 0u);
	EffectStatus::History(StatusSlot, Name, continuous ? "kept" : !historyValid ? "reset: no history (first frame / skipped / RR raw)" : !rectSame ?
		"reset: RenderScale rect changed" : TheShaderManager->GameState.isCameraCut ? "reset: camera cut" : now - lastTime >= 0.5 || now - lastTime < 0.0 ?
		"reset: a gap over 0.5 s" : "reset: shared rule (jump / size)");
	const int readIndex = historyIndex;
	const int writeIndex = historyIndex ^ 1;
	static const float HistoryShare = 0.9f;
	static const float MotionPixels = 4.0f;
	const UInt32 noiseFrame = sharedNoise ? TemporalBackbone::EffectIndex(TemporalBackbone::OffsetAmbientLight) : frameNumber % 1024;
	D3DXVECTOR4 temporalData(temporal && continuous ? HistoryShare : 0.0f, MotionPixels, (float)noiseFrame, jitterDelta.x);
	D3DXMATRIX reproject;
	D3DXMatrixIdentity(&reproject);
	if (continuous) BounceLightReprojection(TheRenderManager->viewMatrix, TheRenderManager->CameraPosition, lastView, lastCameraPos, lastProj, &reproject);

	// Pack ALExtConstants once for the entire pass chain (zero D3DX handle readbacks).
	ALExtConstants ubo;
	FillBaseUbo(*this, ubo);
	ubo.matrices[3] = reproject;
	ubo.vectors[3] = layout;
	ubo.vectors[4] = flags;
	ubo.vectors[5] = interiorData;
	ubo.vectors[6] = D3DXVECTOR4(sceneLight.x, sceneLight.y, sceneLight.z, gridColour);
	ubo.vectors[7] = temporalData;
	ubo.vectors[8] = edges;
	ubo.vectors[20] = sunFarFlags;
	ubo.vectors[21] = gridOriginVec;
	ubo.vectors[22] = gridOrigin1Vec;
	ubo.vectors[23] = gridData;
	ubo.vectors[25] = D3DXVECTOR4(0.0f, gridBlocking, 0.0f, 0.0f);
	ubo.tailVectors[1] = reach;
	ubo.tailVectors[2] = bump;
	ID3D9NvrExtBuffer* uniforms = ExtUniforms(extUniforms, &ubo, sizeof(ubo));

	static GpuTimer passTimers[8] = { GpuTimer("  Ambient light prepare (half)"), GpuTimer("  Ambient light estimate (half)"),
		GpuTimer("  Ambient light blur X (half)"), GpuTimer("  Ambient light blur Y (half)"), GpuTimer("  Ambient light accumulate (half)"),
		GpuTimer("  Ambient light balance samples (indoors)"), GpuTimer("  Ambient light balance (indoors)"), GpuTimer("  Ambient light apply (full)") };
	D3DVIEWPORT9 statsViewport = { 0, 0, (DWORD)StatsWidth, (DWORD)StatsHeight, 0.0f, 1.0f }, balanceViewport = { 0, 0, 1, 1, 0.0f, 1.0f };
	bool rrRaw = false;
	bool giDenoised = false;
	bool giNoBlur = false;

	auto estimateRT = [&](IDirect3DSurface9* const* targets, IDirect3DTexture9* ssgiOverride) -> bool {
		bool drawn = false;
		static bool rtChecked = false, rtFile = false;
		if (!rtChecked) { rtChecked = true; rtFile = DxvkCompute::HasSpirv("AmbientLightEstimateRT"); }
		IDirect3DTexture9* rtRaw = rtFile && RtAmbient::AOReady() ? RtRaw() : nullptr;
		if (rtRaw) {
			static GpuTimer rtTimer("  Ambient light RT estimate (half)");
			GpuProfileScope rtGpu(rtTimer, Device);
			IDirect3DTexture9* rtVis = RtDenoised(Device);
			IDirect3DTexture9* rtGIClean = (!ssgiOverride && rtGI) ? RtDenoisedGI(Device) : nullptr;
			IDirect3DTexture9* giSource = ssgiOverride ? ssgiOverride : (rtGIClean ? rtGIClean : rtGI);
			const UINT giFlag = ssgiOverride ? 0x300u : (rtGI ? 0x100u : 0u);
			IDirect3DBaseTexture9* rtTextures[] = { prepTexture, rtVis ? rtVis : rtRaw, giSource ? (IDirect3DBaseTexture9*)giSource : (IDirect3DBaseTexture9*)rtRaw };
			drawn = ExtDrawUbo(ExtEstimateRT, targets, 2, rtTextures, (UINT)RtAmbient::Current.DebugView | giFlag, reducedRect, uniforms);
			if (drawn && giSource) giDrawn = true;
			giDenoised = drawn && rtGIClean && giSingleHistory;
			giNoBlur = drawn && rtGIClean;
			if (drawn && Upscaler::RayReconstructionWantsRaw()) {
				rrRaw = true;
				ubo.vectors[7].x = 0.0f;
				uniforms = ExtUniforms(extUniforms, &ubo, sizeof(ubo));
				static bool logged = false;
				if (!logged) { logged = true; Logger::Log("UNOFFICIAL DLSS RR: AmbientLight: its own denoiser is skipped (RR denoises the raw signal)"); }
			}
		}
		return drawn;
	};

	bool allOk = (uniforms != nullptr);
	IDirect3DBaseTexture9* const depth = ExtFileTexture("TESR_DepthBuffer");
	IDirect3DBaseTexture9* const normals = rawNormals;
	IDirect3DBaseTexture9* const viewModel = TheTextureManager->DepthTextureViewModel;
	IDirect3DBaseTexture9* const grid = gridUse ? gridAccum[gridAccumIndex] : nullptr;
	IDirect3DBaseTexture9* const gridColourTex = gridUse && gridColorValid ? gridAccumColor[gridAccumIndex] : nullptr;

	for (UINT p = 0; p < 8 && allOk; ++p) {
		if ((p == 5 || p == 6) && !balanceRuns) continue;
		if (p == 0 && prepared) continue;
		if ((p == 2 || p == 3) && rrRaw) continue;
		if (p == 1 && giOn) {
			static GpuTimer lightTimer("  Ambient light GI light (half)");
			GpuProfileScope gpu(lightTimer, Device);
			IDirect3DSurface9* lightTarget = giLightSurface;
			IDirect3DBaseTexture9* lightTextures[] = { scene };
			giLightReady = ExtDrawUbo(ExtGILight, &lightTarget, 1, lightTextures, 0, reducedRect, uniforms);
			if (giLightReady && ++giFrames == 1) Logger::Log("UNOFFICIAL AmbientLight: ComputeGI running (%ux%u, quality %d: %d slices x %d taps, thickness %.0f, strength %.2f%s).",
				half.Width, half.Height, giQuality, giQuality == 0 ? 2 : giQuality == 1 ? 3 : 4, giQuality == 0 ? 8 : giQuality == 1 ? 12 : 16, giThickness, giStrength,
				giThinOcclusion ? ", thin occlusion" : "");
		}
		const bool apply = p == 7;
		IDirect3DSurface9* destination = apply ? finalTarget : p == 0 ? prepSurface : p == 4 ? historySurface[writeIndex] :
			p == 5 ? statsSurface : p == 6 ? balanceSurface[balanceWrite] : bufferSurface[p == 2 ? 1 : 0];
		IDirect3DSurface9* targets[2] = { destination, occlusionHistorySurface[writeIndex] };
		bool drawn = false;
		GpuProfileScope gpu(passTimers[p], Device);
		if (p == 0) {
			IDirect3DBaseTexture9* textures[] = { depth, normals, viewModel };
			drawn = ExtDrawUbo(ExtPrepare, targets, 1, textures, 0, reducedRect, uniforms);
		}
		else if (p == 1) {
			IDirect3DSurface9* estTargets[2] = { bufferSurface[0], bentSurface };
			IDirect3DBaseTexture9* textures[] = { prepTexture, BlueNoiseTexture(), giLightTexture };
			if (giLightReady && RtAmbient::AOReady() && bufferSurface[1] && bufferTexture[1]) {
				// Orthogonal RT AO (AOMode=2) + SSGI/Hybrid (GIMode=1/3): compute SSGI into buffer[1], then composite RT AO + SSGI into buffer[0].
				IDirect3DSurface9* ssgiTargets[2] = { bufferSurface[1], bentSurface };
				if (ExtDrawUbo((ExtShader)(ExtGIEstimate0 + giQuality), ssgiTargets, 2, textures, 0, reducedRect, uniforms))
					drawn = estimateRT(estTargets, bufferTexture[1]);
			}
			if (!drawn && !giLightReady) drawn = estimateRT(estTargets, nullptr);
			if (!drawn && giLightReady) drawn = giDrawn = ExtDrawUbo((ExtShader)(ExtGIEstimate0 + giQuality), estTargets, 2, textures, 0, reducedRect, uniforms);
			if (!drawn) {
				IDirect3DTexture9* rtGIClean = rtGI ? RtDenoisedGI(Device) : nullptr;
				IDirect3DTexture9* rtGIUsed = rtGIClean ? rtGIClean : rtGI;
				textures[2] = rtGIUsed;
				drawn = ExtDrawUbo(ExtEstimate, estTargets, 2, textures, rtGIUsed ? 0x100u : 0u, reducedRect, uniforms);
				if (drawn && rtGIUsed) {
					giDrawn = true;
					giDenoised = rtGIClean && giSingleHistory;
					giNoBlur = rtGIClean != nullptr;
				}
			}
		}
		else if (p == 2 || p == 3) {
			IDirect3DBaseTexture9* textures[] = { depth, bufferTexture[p == 2 ? 0 : 1], materialTexture };
			drawn = ExtDrawUbo(ExtBlur, targets, 1, textures,
				(p == 3 ? 1u : 0u) | (giNoBlur ? 2u : 0u) | (giNoBlur && giGrassBlur ? 4u : 0u) | (materialTexture ? 8u : 0u), reducedRect, uniforms);
		}
		else if (p == 4) {
			const bool objectMotion = ObjectMotion::Ready();
			if (giDrawn) {
				IDirect3DBaseTexture9* giTextures[] = { bufferTexture[0], prepTexture, occlusionHistory[readIndex], historyTexture[readIndex],
					objectMotion ? (IDirect3DBaseTexture9*)ObjectMotion::Texture : nullptr, bentTexture };
				drawn = ExtDrawUbo(ExtGIAccumulate, targets, 2, giTextures, (giDenoised ? 1u : 0u) | (objectMotion ? 4u : 0u), reducedRect, uniforms);
			}
			if (!drawn) giDrawn = false;
			IDirect3DBaseTexture9* textures[] = { bufferTexture[0], prepTexture, occlusionHistory[readIndex],
				objectMotion ? (IDirect3DBaseTexture9*)ObjectMotion::Texture : nullptr, bentTexture };
			if (!drawn) drawn = ExtDrawUbo(ExtAccumulate, targets, 2, textures, objectMotion ? 4u : 0u, reducedRect, uniforms);
		}
		else if (p == 5) {
			IDirect3DBaseTexture9* textures[] = { scene, depth, viewModel, occlusionHistory[writeIndex], normals, grid, gridColourTex, albedoTexture, materialTexture };
			drawn = ExtDrawUbo(ExtStats, targets, 1, textures, 0, statsViewport, uniforms);
		}
		else if (p == 6) {
			IDirect3DBaseTexture9* textures[] = { statsTexture, balanceTexture[balanceRead] };
			drawn = ExtDrawUbo(ExtReduce, targets, 1, textures, 0, balanceViewport, uniforms);
		}
		else {
			IDirect3DBaseTexture9* waveStage = Constants.Data2.w > 11.5f && gridUse ? gridGeometry : gridScreenValid ? gridScreen[gridScreenIndex] : nullptr;
			IDirect3DBaseTexture9* balance = interiorMode ? balanceTexture[balanceRuns ? balanceWrite : balanceRead] : nullptr;
			IDirect3DBaseTexture9* texturesGI[] = { scene, sunFar, depth, normals, ExtFileTexture("TESR_PointShadowBuffer"), skyVisTexture, viewModel,
				occlusionHistory[writeIndex], waveStage, grid, gridColourTex, balance, bufferTexture[0], albedoTexture,
				giDebugTexture ? giDebugTexture : historyTexture[writeIndex], shadingNormals, materialTexture };
			IDirect3DBaseTexture9* texturesPlain[] = { scene, sunFar, depth, normals, ExtFileTexture("TESR_PointShadowBuffer"), skyVisTexture, viewModel,
				occlusionHistory[writeIndex], waveStage, grid, gridColourTex, balance, bufferTexture[0], albedoTexture,
				shadingNormals, materialTexture };
			const UINT variant = (skyVisTexture ? 1u : 0u) | (waveStage ? 2u : 0u);
			D3DVIEWPORT9 applyViewport = original;
			if (RenderRect::Active()) {
				applyViewport.Width = RenderRect::Width(original.Width);
				applyViewport.Height = RenderRect::Height(original.Height);
			}
			if (giDrawn) {
				if (!interiorMode && Constants.Data2.w < 0.5f && (variant & 2u) == 0u)
					drawn = ExtDrawUbo(ExtGIApplyFast, targets, 1, texturesGI, variant, applyViewport, uniforms);
				if (!drawn) drawn = ExtDrawUbo(ExtGIApply, targets, 1, texturesGI, variant, applyViewport, uniforms);
			}
			if (!drawn) drawn = ExtDrawUbo(ExtApply, targets, 1, texturesPlain, variant, applyViewport, uniforms);
			if (giDrawn && drawn && giFrames == 1) Logger::Log("UNOFFICIAL AmbientLight: ComputeGI's bounce light applied (GI pass, accumulate, apply as Vulkan passes).");
		}
		if (!drawn) {
			static bool passFailLogged = false;
			if (!passFailLogged) { passFailLogged = true; Logger::Log("UNOFFICIAL AmbientLight: Vulkan pass %u failed.", p); }
			allOk = false;
		}
	}

	prepared = false;
	if (allOk && balanceRuns) {
		balanceIndex = balanceWrite;
		balanceValid = true;
	}
	if (allOk) {
		historyIndex = writeIndex;
		historyValid = true;
		lastView = TheRenderManager->viewMatrix;
		lastInvView = TheRenderManager->InvViewMatrix;
		lastCameraPos = TheRenderManager->CameraPosition;
		lastProj = TheRenderManager->projMatrix;
		lastTime = now;
		frameNumber++;
		if (rrRaw) historyValid = false;
	}
	else historyValid = false;
	Device->SetRenderTarget(0, RenderTarget);
	Device->SetViewport(&original);
	Device->SetDepthStencilSurface(depthSurface);
	if (depthSurface) depthSurface->Release();
	if (allOk) {
		EffectStatus::Note(StatusSlot, Name, EffectStatus::Drawn);
		if (chained) chain.Commit();
		else Device->StretchRect(RenderTarget, NULL, RenderedSurface, NULL, D3DTEXF_NONE);
		shadowApplied = shadow;
	}
	else {
		EffectStatus::Note(StatusSlot, Name, EffectStatus::Skipped, "Vulkan pass failed");
		static bool reported = false;
		if (!reported) Logger::Log("UNOFFICIAL AmbientLight: Vulkan render failed.");
		reported = true;
	}
	renderTime = timer.LogTime("AmbientLight::Render");
}
