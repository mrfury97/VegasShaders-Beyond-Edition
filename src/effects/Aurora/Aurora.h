#pragma once

// UNOFFICIAL: Aurora Borealis (Effects\Aurora.fx.hlsl + Compute\AuroraMarch.frag / AuroraComposite.frag).
// Renders multi-layer 3D volumetric northern lights (tall vertical ray-striated curtains + broad sweeping
// overhead ribbons) into a half-resolution HDR buffer, then composites pre-particles into the linear world
// sky right before VolumetricClouds so mountains/buildings occlude cleanly, stars shine through, clouds
// silhouette in front, and snow/particles/fog/bloom/reflections all interact naturally.
class AuroraEffect : public EffectRecord
{
public:
	AuroraEffect() : EffectRecord("Aurora") {};
	~AuroraEffect();

	struct SettingsStruct {
		int		Preset;				// 0 Dynamic Night Cycle, 1 Skyrim Violet-Aqua, 2 Emerald Ribbon, 3 Nordic Teal, 4 Custom
		int		Schedule;			// 0 Every Clear Night, 1 Rare Nightly Cycle, 2 Snow/Cold Only, 3 Always On (Preview)
		float	Intensity;			// overall brightness multiplier
		float	CurtainHeight;		// vertical reach of the aurora shell (0.4 .. 2.0)
		float	Scale;				// horizontal curtain pattern scale (0.4 .. 2.5)
		float	Speed;				// animation drift & shimmer speed (0 .. 3.0)
		float	Striation;			// vertical ray shaft sharpness (0 .. 1)
		float	RibbonMix;			// balance between tall vertical curtains (0) and broad sweeping ribbons (1)
		int		Steps;				// half-res raymarch steps (10 .. 36)
		float	AmbientStrength;	// subtle night sky ambient tint added to PBR IblAmbient (0 .. 1)
		float	WaterReflections;	// aurora intensity drawn into water planar reflections (0 .. 1.5)
		float	CloudAttenuation;	// how strongly overcast/stormy weather dims the aurora (0 .. 1)
		float	BottomColorR, BottomColorG, BottomColorB;
		float	MidColorR, MidColorG, MidColorB;
		float	TopColorR, TopColorG, TopColorB;
	};
	SettingsStruct	Settings = {};

	struct ConstantsStruct {
		D3DXVECTOR4	Params0;		// x: effectiveIntensity, y: curtainHeight, z: scale, w: timeSec
		D3DXVECTOR4	Params1;		// x: striation, y: ribbonMix, z: steps, w: frameIndex
		D3DXVECTOR4	Params2;		// x: bottomBoost, y: foldBoost, z: nightSeed, w: farZ
		D3DXVECTOR4	BottomColor;	// rgb: linear lower rim color, a: bottomBandWidth
		D3DXVECTOR4	MidColor;		// rgb: linear core color, a: curtainSharpness
		D3DXVECTOR4	TopColor;		// rgb: linear upper veil color, a: ribbonSharpness
		D3DXVECTOR4	Jitter;			// xy: auroraTexelSize, zw: taaJitterUV
		D3DXVECTOR4	ReflectData;	// x: reflectionStrength, yz: 1/w, 1/h, w: farPlaneDepth
		D3DXMATRIX	ReflectInvVP;	// water reflection camera clip -> world direction
	};
	ConstantsStruct	Constants = {};

	struct TexturesStruct {
		IDirect3DTexture9* BufferTexture = nullptr;
		IDirect3DSurface9* BufferSurface = nullptr;
	};
	TexturesStruct	Textures;

	void	RegisterConstants() override;
	void	RegisterTextures() override;
	void	UpdateSettings() override;
	void	UpdateConstants() override;
	void	OnDeviceLost(bool shutdown = false);
	bool	ShouldRender() override;
	bool	ExtSupportsRenderRect() const override { return true; }
	bool	ExtRender(IDirect3DDevice9* Device, IDirect3DSurface9* RenderTarget, IDirect3DSurface9* RenderedSurface,
					  UINT techniqueIndex, bool ClearRenderTarget, IDirect3DSurface9* SourceBuffer) override;

	// Pre-particles world sky path (called from Render.cpp right before VolumetricClouds).
	void	RenderBuffersForWorld(IDirect3DDevice9* Device);
	void	CompositeIntoWorldSky(IDirect3DDevice9* Device);
	// Fallback HDR chain composite (called from EffectChain::PreStep_Aurora if WorldSky did not draw).
	void	RenderAurora(IDirect3DDevice9* Device, IDirect3DSurface9* RenderTarget,
						 IDirect3DSurface9* RenderedSurface, IDirect3DSurface9* SourceSurface);

	// Planar water reflection pass (called right before VolumetricClouds draws into the water reflection,
	// or standalone at EndReflectionPass when VolumetricClouds is off).
	void	DrawIntoReflectionSurface(IDirect3DDevice9* Device, IDirect3DSurface9* target, IDirect3DSurface9* depth,
									  const D3DXMATRIX& view, const D3DXMATRIX& proj);
	void	CaptureReflection(IDirect3DDevice9* Device);
	void	EndReflectionPass(IDirect3DDevice9* Device);
	bool	ReflectionWanted() const;

	// Subtle linear-space ambient night sky tint contributed by active aurora (read by PBR::UpdateConstants).
	bool	CurrentAmbientTint(D3DXVECTOR3& outLinearRgb) const;

	float	EffectiveIntensity() const { return effectiveIntensity; }

private:
	void	RenderMarchBuffer(IDirect3DDevice9* Device);
	void	SyncSamplerCache(IDirect3DDevice9* Device);
	void	ReleaseStateBlocks();

	ExtPass				extMarch;
	ExtPass				extComposite;
	ExtUniformBuffer	extUniforms;

	IDirect3DStateBlock9*	worldBufState = nullptr;
	IDirect3DStateBlock9*	worldSkyState = nullptr;
	IDirect3DStateBlock9*	reflectState = nullptr;

	IDirect3DSurface9*		reflectTarget = nullptr;
	IDirect3DSurface9*		reflectDepth = nullptr;
	D3DXMATRIX				reflectView = {};
	D3DXMATRIX				reflectProj = {};
	bool					reflectNoted = false;

	CachedHandle			worldSkyCache;
	CachedHandle			reflectTechCache;

	UINT	bufWidth = 0;
	UINT	bufHeight = 0;
	UINT	frame = 0;
	UInt32	buffersFrame = UINT_MAX;
	UInt32	worldSkyFrame = UINT_MAX;
	UInt32	reflectDrawnFrame = UINT_MAX;

	float	effectiveIntensity = 0.0f;
	float	animTime = 0.0f;
	double	lastClockTime = -1.0;
	D3DXVECTOR3	ambientTintLinear = D3DXVECTOR3(0.0f, 0.0f, 0.0f);
};
