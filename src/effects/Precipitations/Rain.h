#pragma once

class RainEffect : public EffectRecord
{
public:
	RainEffect() : EffectRecord("Precipitations") {
		Constants.Data = D3DXVECTOR4(0, 0, 0, 0);
		Constants.Aspect = D3DXVECTOR4(0, 0, 0, 0);
		Constants.WorldData = D3DXVECTOR4(1.0f, 1.0f, 0.72f, 1.0f);
		Constants.WorldAspect = D3DXVECTOR4(1.0f, 1800.0f, 1.0f, 0.75f);
		Constants.WorldWind = D3DXVECTOR4(0.0f, 0.0f, 0.0f, 0.0f);
		Constants.WorldOrigin1 = D3DXVECTOR4(0.0f, 0.0f, 0.0f, 0.0f);
		Constants.WorldOrigin2 = D3DXVECTOR4(0.0f, 0.0f, 0.0f, 0.0f);
		Constants.FlashPosReach = D3DXVECTOR4(0.0f, 0.0f, 0.0f, 0.0f);
		Constants.FlashDirCos = D3DXVECTOR4(0.0f, 0.0f, 1.0f, 0.0f);
		Constants.FlashColorInner = D3DXVECTOR4(0.0f, 0.0f, 0.0f, 0.0f);
	};

	struct RainStruct {
		D3DXVECTOR4		Data;			// x: rain amount (0..1), y: VerticalScale, z: Speed, w: Opacity
		D3DXVECTOR4		Aspect;			// x: Refraction, y: Coloring, z: Bloom, w: SkipHiddenLayers
		D3DXVECTOR4		WorldData;		// UNOFFICIAL 2026-12-20: x WorldDensity, y WorldSpeed, z WorldOpacity, w WorldDropSize
		D3DXVECTOR4		WorldAspect;	// x WorldStreakLength, y WorldDistance, z WorldRefraction, w WorldSplashes
		D3DXVECTOR4		WorldWind;		// x windKx, y windKy, z timeWrapped, w WorldWind setting
		D3DXVECTOR4		WorldOrigin1;	// xyz Tier-1 sheared camera origin wrapped mod 256 cells, w waterHeight
		D3DXVECTOR4		WorldOrigin2;	// xyz Tier-2 sheared camera origin wrapped mod 256 cells, w sunAmount
		D3DXVECTOR4		FlashPosReach;	// xyz camera-relative flashlight pos, w reach (0 = off)
		D3DXVECTOR4		FlashDirCos;	// xyz flashlight axis, w cosOuter
		D3DXVECTOR4		FlashColorInner;// rgb linear flashlight color, w cosInner
	};
	RainStruct	Constants;

	bool	WorldSpace = true;
	UINT	Technique();

	void	UpdateConstants();
	void	RegisterConstants();
	void	UpdateSettings();
	bool	ShouldRender();
	void	OnDeviceLost();
	// UNOFFICIAL 2026-10-25 (NVR DXVK): technique 0 = Compute\Precipitations.frag, technique 1 = Compute\PrecipitationsWorld.frag
	bool	ExtRender(IDirect3DDevice9* Device, IDirect3DSurface9* RenderTarget, IDirect3DSurface9* RenderedSurface, UINT techniqueIndex, bool ClearRenderTarget, IDirect3DSurface9* SourceBuffer) override;
private:
	ExtPass				extPass;
	ExtPass				extWorldPass;
	ExtUniformBuffer	extWorldUniforms;

	double				fallScroll1 = 0.0;
	double				fallScroll2 = 0.0;
	double				lastClock = -1.0;
	float				smoothWindKx = 0.0f;
	float				smoothWindKy = 0.0f;
	UInt32				tickFrame = ~0u;
};