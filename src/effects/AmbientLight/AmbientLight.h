#pragma once

#include "../../core/NvrDxvkExt.h"
#include <string>

// Unified pure-Vulkan Indirect Lighting effect (AO + Skylighting + GI).
// Replaces legacy AmbientOcclusion, BounceLight, and D3D9 AmbientLight paths with one
// direct-UBO Vulkan pipeline: GTAO + Multi-Bounce Colored AO + Bent Normals, HeightMap/RT Sky,
// and SSGI / 3D LightGrid / Hybrid / RT GI.
class AmbientLightEffect : public EffectRecord
{
public:
	bool	TargetParkable(const char* SamplerName) override {
		return strncmp(SamplerName, "NVR_AmbientLight", 16) == 0 ||
			strncmp(SamplerName, "NVR_RTAO", 8) == 0 ||
			strncmp(SamplerName, "NVR_RTGI", 8) == 0;
	}
	bool	VulkanOnly() const override { return true; }
	AmbientLightEffect() : EffectRecord("AmbientLight") {};

	struct ConstantsStruct {
		D3DXVECTOR4	Data;	// x: radius, y: occlusion strength, z: GI bounce strength, w: draw distance
		D3DXVECTOR4	Data2;	// x: darkest occlusion, y: brightness fade, z: blur radius, w: debug view
	};
	ConstantsStruct	Constants = {};

	// Clean 23-key unified mode & tuning state
	int		aoMode = 1;					// 0 Off, 1 Raster GTAO + Multi-Bounce + Bent Normals, 2 RT AO
	int		skyMode = 1;				// 0 Off, 1 HeightMap Skylighting, 2 RT Sky
	int		giMode = 3;					// 0 Off, 1 SSGI, 2 LightGrid, 3 Hybrid (SSGI + LightGrid), 4 RT GI
	int		quality = 1;				// 0 Performance, 1 Balanced, 2 High
	bool	rtMultiBounce = true;		// RT multi-bounce radiance cache (when giMode == 4)

	float	skyStrength = 0.65f;
	float	skyDistance = 4000.0f;
	bool	skyDarkenReflections = true;
	float	giStrengthExterior = 1.2f;
	float	giStrengthNight = 0.6f;
	float	giStrengthInterior = 1.5f;
	float	giDistance = 2000.0f;
	float	glowStrength = 1.0f;

	// Half-res Vulkan working & temporal buffers
	IDirect3DTexture9*	prepTexture = nullptr;
	IDirect3DSurface9*	prepSurface = nullptr;
	IDirect3DTexture9*	bufferTexture[2] = {};
	IDirect3DSurface9*	bufferSurface[2] = {};
	IDirect3DTexture9*	bentTexture = nullptr;
	IDirect3DSurface9*	bentSurface = nullptr;
	bool				multiBounceAO = true;
	bool				buffersTried = false;
	D3DXVECTOR4			sceneLight = D3DXVECTOR4(0.0f, 0.0f, 0.0f, 1.0f);
	IDirect3DTexture9*	historyTexture[2] = {};
	IDirect3DSurface9*	historySurface[2] = {};
	IDirect3DTexture9*	occlusionHistory[2] = {};
	IDirect3DSurface9*	occlusionHistorySurface[2] = {};
	int					historyIndex = 0;
	bool				historyValid = false;

	bool				exteriorBalance = true;
	bool				giGrassBlur = true;
	bool				giSingleHistory = true;
	float				ambientReplace = 0.0f;
	float				ambientFloor = 0.20f;
	float				ambientReplaceInterior = 0.0f;
	float				ambientFloorInterior = 0.20f;
	bool				roomShareSet = false;
	float				AmbientReplaceNow() const;
	float				AmbientFloorNow() const { return ambientFloor; }
	bool				AmbientReplaceActive() const;

	bool				temporal = true;
	D3DXMATRIX			lastView, lastInvView, lastProj;
	D3DXVECTOR4			lastCameraPos = D3DXVECTOR4(0.0f, 0.0f, 0.0f, 0.0f);
	double				lastTime = 0.0;
	unsigned			frameNumber = 0;

	// 3D Light Grid (LPV world bounce)
	static const int	GridSunMapSize = 256;
	static const int	GridAtlasSize = 128;
	static const int	GridAtlasWidth = 256;
	bool				gridFine = true;
	double				gridPendingOrigin1[3] = {};
	double				gridOrigin1[3] = {};
	bool				gridFineValid = false;
	float				gridBounce = 0.0f;
	float				gridCell = 200.0f;
	int					gridSteps = 6;
	float				gridSpread = 0.25f;
	float				gridBlocking = 1.0f;
	IDirect3DTexture9*	gridGeometry = nullptr;
	IDirect3DSurface9*	gridGeometrySurface = nullptr;
	float				gridScreenStrength = 6.0f;
	float				gridColour = 0.40f;
	static const int	StatsWidth = 16, StatsHeight = 9;
	bool				interiorBalance = true;
	float				interiorBounceShare = 1.0f;
	bool				noEdgeOutline = true;
	bool				edgeReject = true;
	bool				temporalJitterFix = true;
	bool				minReach = true;
	float				minReachTexels = 0.75f;
	D3DXVECTOR2			lastDepthJitter = D3DXVECTOR2(0.0f, 0.0f);
	D3DXVECTOR2			jitterDelta = D3DXVECTOR2(0.0f, 0.0f);
	bool				fullResBuffers = false;
	bool				albedoBuffer = true;
	float				albedoFallbackCap = 0.12f;
	bool				albedoLogged = false;
	int					normalSmoothing = 32;
	float				normalSmoothingWorld = 0.0f;
	float				horizonBias = 0.0f;
	bool				prepared = false;
	bool				RenderPrepare(IDirect3DDevice9* Device);
	IDirect3DTexture9*	SmoothedNormals() const { return prepared ? prepTexture : nullptr; }
	void				OnDeviceLost(bool shutdown = false);

	IDirect3DTexture9*	statsTexture = nullptr;
	IDirect3DSurface9*	statsSurface = nullptr;
	IDirect3DTexture9*	balanceTexture[2] = {};
	IDirect3DSurface9*	balanceSurface[2] = {};
	int					balanceIndex = 0;
	bool				balanceValid = false;

	IDirect3DTexture9*	gridScreen[2] = {};
	IDirect3DSurface9*	gridScreenSurface[2] = {};
	IDirect3DTexture9*	gridScreenColor[2] = {};
	IDirect3DSurface9*	gridScreenColorSurface[2] = {};
	bool				gridWallMemory = true;
	IDirect3DTexture9*	gridScreenWalls[2] = {};
	IDirect3DSurface9*	gridScreenWallsSurface[2] = {};
	bool				gridWallsValid = false;
	static const int	GridLampsMax = 32;
	float				gridLamps = 8.0f;
	int					gridScreenIndex = 0;
	bool				gridScreenValid = false;
	double				gridScreenOrigin[3] = {};
	bool				gridSunActive = false;
	bool				GridMoveOrDue(bool isSun, const D3DXVECTOR3* sunDir = nullptr, bool* outNeedSunMap = nullptr);
	IDirect3DTexture9*	gridSunTexture = nullptr;
	IDirect3DSurface9*	gridSunSurface = nullptr;
	IDirect3DSurface9*	gridSunDepth = nullptr;
	IDirect3DTexture9*	gridSunColorTexture = nullptr;
	IDirect3DSurface9*	gridSunColorSurface = nullptr;
	bool				gridSunHasColor = false;
	bool				gridColorReady = false;
	bool				gridColorValid = false;
	IDirect3DTexture9*	gridWaveColor[2] = {};
	IDirect3DSurface9*	gridWaveColorSurface[2] = {};
	IDirect3DTexture9*	gridAccumColor[2] = {};
	IDirect3DSurface9*	gridAccumColorSurface[2] = {};
	IDirect3DTexture9*	gridWave[2] = {};
	IDirect3DSurface9*	gridWaveSurface[2] = {};
	IDirect3DTexture9*	gridAccum[2] = {};
	IDirect3DSurface9*	gridAccumSurface[2] = {};
	int					gridAccumIndex = 0;
	bool				gridBuffersTried = false;
	bool				gridSunFresh = false;
	bool				gridSunPropagateDue = false;
	bool				gridValid = false;
	double				gridOrigin[3] = {};
	double				gridPendingOrigin[3] = {};
	unsigned			gridFrame = 0;
	D3DXVECTOR3			gridSunLastDir = D3DXVECTOR3(0.0f, 0.0f, 0.0f);
	D3DXVECTOR3			gridSunLastColor = D3DXVECTOR3(-1.0f, -1.0f, -1.0f);
	bool				gridSunLastDirValid = false;
	bool				gridLastWasSun = false;
	unsigned			gridFramesSinceUpdate = 0;
	unsigned			gridSunMapFramesSinceDraw = 0;
	UINT				gridRenderedFrame = 0;
	float				gridSunTexel = 1.0f;
	D3DXMATRIX			gridSunToGrid, gridToSun;
	ShadowsExteriorEffect::ShadowMapSettings gridSunMap = {};

	int		FillGridLamps(D3DXVECTOR4* outPos, D3DXVECTOR4* outColor);
	bool	RenderGridExt(bool sun, bool screen, bool fine, bool walls, bool colour, const D3DXVECTOR4& origin, const D3DXVECTOR4& data,
				const D3DXVECTOR4& light, const D3DXVECTOR4& shift, int& outAccum);
	void	EnsureGridBuffers();
	bool	WantsGridSunMap(const D3DXVECTOR3& sunDir);
	D3DXMATRIX GridSunViewProj(const D3DXVECTOR3& sunDir);
	void	RenderGrid(IDirect3DDevice9* Device, bool sun, bool screen);

	// Folded SunShadowApply
	bool				foldShadow = false;
	bool				shadowApplied = false;

	// Unified Skylighting v2 (HeightMap / RT Sky)
	bool				skyReady = false;
	bool				SkyReflections = true;
	float				SkyMinReflection = 0.1f;
	IDirect3DTexture9*	skyTexture = nullptr;
	IDirect3DSurface9*	skySurface = nullptr;
	UINT				skyWidth = 0, skyHeight = 0;
	static bool			SkyV2Active();
	static D3DXVECTOR2	SkyTakeComposite();
	IDirect3DTexture9*	SkyTexture() const { return skyReady ? skyTexture : nullptr; }
	IDirect3DTexture9*	SkyReflectionTexture() const { return SkyReflections ? SkyTexture() : nullptr; }
	void				RenderSkyVisibility(IDirect3DDevice9* Device, IDirect3DTexture9* smoothedNormals = nullptr);
	void				UpdateSkyConstants();
	void				UpdateSkySettings();
	void				RegisterSkyConstants();

	// Unified RT AO / Sky / GI (NvrRtHelper)
	static void			RtRegister();
	static std::string	RtStatusText();
	static IDirect3DSurface9* RtRawSurface();
	void				RtRecord(IDirect3DDevice9* Device);
	void				RtInspect();
	IDirect3DTexture9*	RtRaw();
	IDirect3DTexture9*	RtSkyRaw();
	IDirect3DTexture9*	RtGI();
	IDirect3DTexture9*	RtDenoised(IDirect3DDevice9* Device);
	IDirect3DTexture9*	RtDenoisedGI(IDirect3DDevice9* Device);

	// Pure-Vulkan pass pipelines
	enum ExtShader { ExtPrepare, ExtSmooth, ExtEstimate, ExtBlur, ExtAccumulate, ExtStats, ExtReduce, ExtApply, ExtScreen, ExtInject, ExtPropagate,
		ExtGILight, ExtGIEstimate0, ExtGIEstimate1, ExtGIEstimate2, ExtGIAccumulate, ExtGIApply, ExtGIApplyFast,
		ExtEstimateRT, ExtShaderCount };
	ExtPass				extPasses[ExtShaderCount][NVR_EXT_MAX_TARGETS];
	ExtUniformBuffer	extUniforms;
	ExtPass				extSky, extSkyRT, extInputRT;
	ExtUniformBuffer	extSkyUniforms, extRtUniforms;
	IDirect3DTexture9*	rtInputTexture = nullptr;
	IDirect3DSurface9*	rtInputSurface = nullptr;
	IDirect3DTexture9*	rtRawTexture = nullptr;
	IDirect3DSurface9*	rtRawSurface = nullptr;
	IDirect3DTexture9*	rtGITexture = nullptr;
	IDirect3DSurface9*	rtGISurface = nullptr;
	IDirect3DTexture9*	rtLightTexture = nullptr;
	IDirect3DSurface9*	rtLightSurface = nullptr;
	IDirect3DTexture9*	rtDenoisedTexture = nullptr;
	IDirect3DSurface9*	rtDenoisedSurface = nullptr;
	IDirect3DTexture9*	rtDenoisedGITexture = nullptr;
	IDirect3DSurface9*	rtDenoisedGISurface = nullptr;
	UINT				rtWidth = 0, rtHeight = 0;

	bool	ExtOn() const;
	bool	ExtSupportsRenderRect() const override { return true; }
	bool	ExtDrawUbo(ExtShader Shader, IDirect3DSurface9* const* Targets, UINT TargetCount, IDirect3DBaseTexture9* const* Textures, UINT Variant, const D3DVIEWPORT9& Viewport, ID3D9NvrExtBuffer* Uniforms);
	bool	ExtSkyConstants(ExtUniformBuffer& Uniforms, const D3DXVECTOR4& Layout, const D3DXVECTOR4& SkyLayout);
	bool	ExtSkyVisibility(IDirect3DSurface9* Target, const D3DSURFACE_DESC& Desc, IDirect3DTexture9* OrthoMap, IDirect3DTexture9* SunMask, IDirect3DTexture9* SmoothedNormals);
	bool	ExtSkyVisibilityRT(IDirect3DSurface9* Target, IDirect3DTexture9* SunMask, IDirect3DTexture9* SmoothedNormals);
	IDirect3DBaseTexture9* BlueNoiseTexture();

	// Screen-space GI (Visibility Bitmask SSGI)
	bool				computeGI = true;
	float				giStrength = 1.2f;
	float				giThickness = 100.0f;
	int					giQuality = 1;
	bool				giThinOcclusion = false;
	IDirect3DTexture9*	giLightTexture = nullptr;
	IDirect3DSurface9*	giLightSurface = nullptr;
	bool				giLightTried = false;
	bool				giFailed = false;
	int					giFiles = -1;
	int					giReported = -1;
	UINT				giFrames = 0;
	bool				giDrawn = false;
	bool				GIActive();

	void	EnsureBuffers();
	void	ReleaseRtDynamicTextures();
	void	UpdateConstants() { UpdateSkyConstants(); }
	void	RegisterConstants();
	void	UpdateSettings();
	bool	ShouldRender();
	void	Render(IDirect3DDevice9* Device, IDirect3DSurface9* RenderTarget,
		IDirect3DSurface9* RenderedSurface, UINT techniqueIndex, bool ClearRenderTarget,
		IDirect3DSurface9* SourceBuffer) override;
};
