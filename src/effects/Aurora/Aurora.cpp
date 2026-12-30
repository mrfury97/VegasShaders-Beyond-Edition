#include "Aurora.h"
#include "../VolumetricClouds/VolumetricClouds.h"
#include "../TAA/TAA.h"
#include "../../core/DxvkCompute.h"
#include "../../core/FrameClock.h"
#include "../../core/RtPathTrace.h"
#include <algorithm>
#include <cmath>

namespace {
	static float SmoothStep(float e0, float e1, float x) {
		const float t = std::clamp((x - e0) / (std::max)(e1 - e0, 1.0e-5f), 0.0f, 1.0f);
		return t * t * (3.0f - 2.0f * t);
	}

	static float SrgbToLin(float c) {
		c = std::clamp(c, 0.0f, 1.0f);
		return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f);
	}

	static D3DXVECTOR3 Srgb3ToLin(float r, float g, float b) {
		return D3DXVECTOR3(SrgbToLin(r), SrgbToLin(g), SrgbToLin(b));
	}

	static D3DXVECTOR3 Lerp3(const D3DXVECTOR3& a, const D3DXVECTOR3& b, float t) {
		return D3DXVECTOR3(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t);
	}

	// Deterministic [0, 1] hash for per-night geomagnetic seed / rarity scheduling.
	static float HashNight(int nightIdx, uint32_t salt) {
		uint32_t x = (uint32_t)nightIdx * 747796405u + salt * 2891336453u + 1013904223u;
		x = ((x >> ((x >> 28u) + 4u)) ^ x) * 277803737u;
		x = (x >> 22u) ^ x;
		return (float)(x & 0x00FFFFFFu) / 16777215.0f;
	}

	struct AuroraPalette {
		D3DXVECTOR3 bot;
		D3DXVECTOR3 mid;
		D3DXVECTOR3 top;
		float       botWidth;
		float       botBoost;
		float       foldBoost;
		float       curtainSharp;
		float       ribbonSharp;
		float       ribbonBias; // additive bias applied to user RibbonMix
	};

	static AuroraPalette MakePalette(int id) {
		AuroraPalette p = {};
		switch (id) {
		case 1: // Skyrim Violet-Aqua (Shot 1: crisp electric magenta lower rim, bright aqua-cyan ray shafts, indigo-violet top)
			p.bot = Srgb3ToLin(1.00f, 0.16f, 0.92f);
			p.mid = Srgb3ToLin(0.10f, 0.98f, 0.86f);
			p.top = Srgb3ToLin(0.36f, 0.18f, 0.98f);
			p.botWidth = 0.19f;
			p.botBoost = 1.15f;
			p.foldBoost = 1.15f;
			p.curtainSharp = 5.8f;
			p.ribbonSharp = 4.2f;
			p.ribbonBias = -0.18f;
			break;
		case 2: // Emerald Ribbon (Shot 2: crisp vivid emerald-turquoise sweeping S-ribbons + cobalt-blue lower streamers)
			p.bot = Srgb3ToLin(0.06f, 0.32f, 1.00f);
			p.mid = Srgb3ToLin(0.04f, 0.99f, 0.50f);
			p.top = Srgb3ToLin(0.04f, 0.68f, 0.88f);
			p.botWidth = 0.20f;
			p.botBoost = 0.45f;
			p.foldBoost = 0.88f;
			p.curtainSharp = 5.0f;
			p.ribbonSharp = 4.4f;
			p.ribbonBias = 0.26f;
			break;
		case 3: // Nordic Teal (Shot 3: wide panoramic teal-emerald curtains across horizon & zenith)
		default:
			p.bot = Srgb3ToLin(0.08f, 0.84f, 0.86f);
			p.mid = Srgb3ToLin(0.08f, 0.96f, 0.68f);
			p.top = Srgb3ToLin(0.06f, 0.42f, 0.72f);
			p.botWidth = 0.22f;
			p.botBoost = 0.60f;
			p.foldBoost = 0.78f;
			p.curtainSharp = 4.6f;
			p.ribbonSharp = 3.8f;
			p.ribbonBias = 0.08f;
			break;
		}
		return p;
	}

	static AuroraPalette BlendPalette(const AuroraPalette& a, const AuroraPalette& b, float t) {
		AuroraPalette r;
		r.bot = Lerp3(a.bot, b.bot, t);
		r.mid = Lerp3(a.mid, b.mid, t);
		r.top = Lerp3(a.top, b.top, t);
		r.botWidth     = a.botWidth     + (b.botWidth     - a.botWidth)     * t;
		r.botBoost     = a.botBoost     + (b.botBoost     - a.botBoost)     * t;
		r.foldBoost    = a.foldBoost    + (b.foldBoost    - a.foldBoost)    * t;
		r.curtainSharp = a.curtainSharp + (b.curtainSharp - a.curtainSharp) * t;
		r.ribbonSharp  = a.ribbonSharp  + (b.ribbonSharp  - a.ribbonSharp)  * t;
		r.ribbonBias   = a.ribbonBias   + (b.ribbonBias   - a.ribbonBias)   * t;
		return r;
	}

	// Uniform buffer layout matching Compute/AuroraMarch.frag and Compute/AuroraComposite.frag (std140).
	struct AuroraUniforms {
		D3DXMATRIX	viewTransform;
		D3DXMATRIX	projectionTransform;
		D3DXVECTOR4	params0;
		D3DXVECTOR4	params1;
		D3DXVECTOR4	params2;
		D3DXVECTOR4	bottomColor;
		D3DXVECTOR4	midColor;
		D3DXVECTOR4	topColor;
		D3DXVECTOR4	renderScale;
		D3DXVECTOR4	jitter;
		D3DXVECTOR4	reciprocalResolution;
		D3DXVECTOR4	gameMultisample;
	};
	static_assert(sizeof(AuroraUniforms) == 2 * 64 + 10 * 16, "AuroraUniforms layout must match AuroraMarch.frag");

	// Push block matching AuroraMarch.frag / AuroraComposite.frag.
	struct AuroraPush {
		UInt32 pointIndex;
		UInt32 linearIndex;
		UInt32 pad0;
		UInt32 pad1;
	};
	static_assert(sizeof(AuroraPush) == 16, "AuroraPush size must match AuroraMarch.frag");

	static IDirect3DBaseTexture9* NamedTexture(const char* name) {
		std::string s = name;
		IDirect3DBaseTexture9** slot = TheTextureManager ? TheTextureManager->GetTextureSlotByName(s) : nullptr;
		return slot ? *slot : nullptr;
	}

	static bool IsSnowOrColdWeather(TESWeather* w) {
		if (!w) return false;
		if (w->GetWeatherType() == TESWeather::WeatherType::kType_Snow) return true;
		const char* edid = w->GetEditorName();
		if (edid && *edid) {
			std::string s(edid);
			for (char& c : s) c = (char)tolower((unsigned char)c);
			if (s.find("snow") != std::string::npos || s.find("winter") != std::string::npos ||
				s.find("jacobstown") != std::string::npos || s.find("arctic") != std::string::npos ||
				s.find("blizzard") != std::string::npos) {
				return true;
			}
		}
		return false;
	}
}

AuroraEffect::~AuroraEffect() {
	OnDeviceLost(true);
}

void AuroraEffect::RegisterConstants() {
	TheShaderManager->RegisterConstant("TESR_AuroraParams0",       &Constants.Params0);
	TheShaderManager->RegisterConstant("TESR_AuroraParams1",       &Constants.Params1);
	TheShaderManager->RegisterConstant("TESR_AuroraParams2",       &Constants.Params2);
	TheShaderManager->RegisterConstant("TESR_AuroraBottomColor",   &Constants.BottomColor);
	TheShaderManager->RegisterConstant("TESR_AuroraMidColor",      &Constants.MidColor);
	TheShaderManager->RegisterConstant("TESR_AuroraTopColor",      &Constants.TopColor);
	TheShaderManager->RegisterConstant("TESR_AuroraJitter",        &Constants.Jitter);
	TheShaderManager->RegisterConstant("TESR_AuroraReflectData",   &Constants.ReflectData);
	TheShaderManager->RegisterConstant("TESR_AuroraReflectInvVP",  (D3DXVECTOR4*)&Constants.ReflectInvVP);
}

void AuroraEffect::RegisterTextures() {
	if (!TheRenderManager || !TheTextureManager) return;
	bufWidth = (std::max)((UINT)(TheRenderManager->width / 2u), 1u);
	bufHeight = (std::max)((UINT)(TheRenderManager->height / 2u), 1u);
	TheTextureManager->InitTexture("TESR_AuroraBuffer", &Textures.BufferTexture, &Textures.BufferSurface,
		bufWidth, bufHeight, D3DFMT_A16B16G16R16F);
	Constants.Jitter.x = 1.0f / (float)bufWidth;
	Constants.Jitter.y = 1.0f / (float)bufHeight;
}

void AuroraEffect::UpdateSettings() {
	Settings.Preset           = std::clamp(TheSettingManager->GetSettingI("Shaders.Aurora.Main", "Preset"), 0, 4);
	Settings.Schedule         = std::clamp(TheSettingManager->GetSettingI("Shaders.Aurora.Main", "Schedule"), 0, 3);
	Settings.Intensity        = std::clamp(TheSettingManager->GetSettingF("Shaders.Aurora.Main", "Intensity"), 0.0f, 4.0f);
	Settings.CurtainHeight    = std::clamp(TheSettingManager->GetSettingF("Shaders.Aurora.Main", "CurtainHeight"), 0.4f, 2.0f);
	Settings.Scale            = std::clamp(TheSettingManager->GetSettingF("Shaders.Aurora.Main", "Scale"), 0.4f, 2.5f);
	Settings.Speed            = std::clamp(TheSettingManager->GetSettingF("Shaders.Aurora.Main", "Speed"), 0.0f, 3.0f);
	Settings.Striation        = std::clamp(TheSettingManager->GetSettingF("Shaders.Aurora.Main", "Striation"), 0.0f, 1.0f);
	Settings.RibbonMix        = std::clamp(TheSettingManager->GetSettingF("Shaders.Aurora.Main", "RibbonMix"), 0.0f, 1.0f);
	Settings.Steps            = std::clamp(TheSettingManager->GetSettingI("Shaders.Aurora.Main", "Steps"), 10, 36);
	Settings.AmbientStrength  = std::clamp(TheSettingManager->GetSettingF("Shaders.Aurora.Main", "AmbientStrength"), 0.0f, 1.5f);
	Settings.WaterReflections = std::clamp(TheSettingManager->GetSettingF("Shaders.Aurora.Main", "WaterReflections"), 0.0f, 1.5f);
	Settings.CloudAttenuation = std::clamp(TheSettingManager->GetSettingF("Shaders.Aurora.Main", "CloudAttenuation"), 0.0f, 1.0f);

	Settings.BottomColorR     = std::clamp(TheSettingManager->GetSettingF("Shaders.Aurora.Main", "BottomColorR"), 0.0f, 1.0f);
	Settings.BottomColorG     = std::clamp(TheSettingManager->GetSettingF("Shaders.Aurora.Main", "BottomColorG"), 0.0f, 1.0f);
	Settings.BottomColorB     = std::clamp(TheSettingManager->GetSettingF("Shaders.Aurora.Main", "BottomColorB"), 0.0f, 1.0f);
	Settings.MidColorR        = std::clamp(TheSettingManager->GetSettingF("Shaders.Aurora.Main", "MidColorR"), 0.0f, 1.0f);
	Settings.MidColorG        = std::clamp(TheSettingManager->GetSettingF("Shaders.Aurora.Main", "MidColorG"), 0.0f, 1.0f);
	Settings.MidColorB        = std::clamp(TheSettingManager->GetSettingF("Shaders.Aurora.Main", "MidColorB"), 0.0f, 1.0f);
	Settings.TopColorR        = std::clamp(TheSettingManager->GetSettingF("Shaders.Aurora.Main", "TopColorR"), 0.0f, 1.0f);
	Settings.TopColorG        = std::clamp(TheSettingManager->GetSettingF("Shaders.Aurora.Main", "TopColorG"), 0.0f, 1.0f);
	Settings.TopColorB        = std::clamp(TheSettingManager->GetSettingF("Shaders.Aurora.Main", "TopColorB"), 0.0f, 1.0f);
}

void AuroraEffect::SyncSamplerCache(IDirect3DDevice9* Device) {
	for (UInt32 c = 0; c < TextureShaderValuesCount; c++) {
		const UInt32 stage = TextureShaderValues[c].RegisterIndex;
		if (stage >= 16) continue;
		IDirect3DBaseTexture9* texture = nullptr;
		Device->GetTexture(stage, &texture);
		TheRenderManager->renderState->NoteDeviceTexture(stage, texture);
		if (texture) texture->Release();
		for (int i = 1; i < SamplerStatesMax; i++) {
			DWORD value = 0;
			if (SUCCEEDED(Device->GetSamplerState(stage, (D3DSAMPLERSTATETYPE)i, &value)))
				TheRenderManager->SetSamplerState(stage, (D3DSAMPLERSTATETYPE)i, value);
		}
	}
}

void AuroraEffect::ReleaseStateBlocks() {
	if (worldBufState) { worldBufState->Release(); worldBufState = nullptr; }
	if (worldSkyState) { worldSkyState->Release(); worldSkyState = nullptr; }
	if (reflectState)  { reflectState->Release();  reflectState = nullptr; }
	if (reflectTarget) { reflectTarget->Release(); reflectTarget = nullptr; }
	if (reflectDepth)  { reflectDepth->Release();  reflectDepth = nullptr; }
	reflectNoted = false;
}

void AuroraEffect::OnDeviceLost(bool /*shutdown*/) {
	ReleaseStateBlocks();
	if (TheTextureManager && (Textures.BufferTexture || Textures.BufferSurface))
		TheTextureManager->ForgetTarget("TESR_AuroraBuffer", Textures.BufferTexture, Textures.BufferSurface);
	if (Textures.BufferSurface) { Textures.BufferSurface->Release(); Textures.BufferSurface = nullptr; }
	if (Textures.BufferTexture) { Textures.BufferTexture->Release(); Textures.BufferTexture = nullptr; }
	bufWidth = 0;
	bufHeight = 0;
	DxvkCompute::Drop(extMarch.Pipeline); extMarch.Tried = false;
	DxvkCompute::Drop(extComposite.Pipeline); extComposite.Tried = false;
	DxvkCompute::Drop(extUniforms.Buffer); extUniforms.Size = 0;
	buffersFrame = UINT_MAX;
	worldSkyFrame = UINT_MAX;
	reflectDrawnFrame = UINT_MAX;
}

bool AuroraEffect::ShouldRender() {
	return Enabled && effectiveIntensity > 0.001f &&
		TheShaderManager && TheShaderManager->GameState.isExterior &&
		!TheShaderManager->GameState.isUnderwater;
}

void AuroraEffect::UpdateConstants() {
	effectiveIntensity = 0.0f;
	ambientTintLinear = D3DXVECTOR3(0.0f, 0.0f, 0.0f);

	if (!Enabled || !TheShaderManager || !TheShaderManager->GameState.isExterior || TheShaderManager->GameState.isUnderwater) {
		Constants.Params0 = D3DXVECTOR4(0.0f, Settings.CurtainHeight, Settings.Scale, animTime);
		return;
	}

	// Smooth animation clock (advances once per frame)
	const float dt = (float)(ElapsedOncePerFrame(lastClockTime) * TunedClockRate);
	animTime += std::clamp(dt, 0.0f, 0.25f) * Settings.Speed;
	if (animTime > 100000.0f) animTime = fmodf(animTime, 100000.0f);

	// Game date/hour for deterministic per-night seed & dynamic night-cycle morphing
	TimeGlobals* clock = TimeGlobals::Get();
	const float gameHour = (clock && clock->GameHour) ? fmodf((std::max)(clock->GameHour->data, 0.0f), 24.0f) : 23.0f;
	const float gameDays = (clock && clock->GameDaysPassed) ? clock->GameDaysPassed->data : 1.0f;
	// Keep night index continuous across midnight (20:00..06:00 belongs to the same night)
	const int nightIdx = (int)floorf(gameDays - (gameHour < 12.0f ? 1.0f : 0.0f));
	const float nightSeed = HashNight(nightIdx, 1337u);

	// Astronomical twilight factor from ShaderManager's SunAmount (0 = full night, 1 = full day)
	const float sunDay = std::clamp(TheShaderManager->ShaderConst.SunAmount.x, 0.0f, 1.0f);
	float nightFade = SmoothStep(0.12f, 0.90f, 1.0f - sunDay);

	// Weather attenuation & schedule gating
	Sky* sky = Tes ? Tes->sky : nullptr;
	TESWeather* w0 = sky ? sky->firstWeather : nullptr;
	TESWeather* w1 = sky ? sky->secondWeather : nullptr;
	const float wBlend = sky ? std::clamp(sky->weatherPercent, 0.0f, 1.0f) : 1.0f;

	float cloudFactor = 1.0f;
	if (Settings.CloudAttenuation > 0.001f) {
		float overcast = 0.0f;
		if (VolumetricCloudsEffect* clouds = TheShaderManager->Effects.VolumetricClouds; clouds && clouds->Enabled) {
			overcast = SmoothStep(0.42f, 0.92f, std::clamp(clouds->Constants.Shape.z, 0.0f, 1.0f));
		} else if (w0) {
			auto wOver = [](TESWeather* w) -> float {
				if (!w) return 0.0f;
				switch (w->GetWeatherType()) {
				case TESWeather::WeatherType::kType_Cloudy: return 0.35f;
				case TESWeather::WeatherType::kType_Rainy:  return 0.85f;
				case TESWeather::WeatherType::kType_Snow:   return 0.25f;
				default: return 0.0f;
				}
			};
			overcast = w1 ? (wOver(w1) + (wOver(w0) - wOver(w1)) * wBlend) : wOver(w0);
		}
		cloudFactor = 1.0f - overcast * Settings.CloudAttenuation * 0.82f;
	}

	float scheduleFactor = 1.0f;
	switch (Settings.Schedule) {
	case 0: // Every Clear Night
		scheduleFactor = nightFade * cloudFactor;
		break;
	case 1: { // Rare Nightly Cycle (~38% of nights have auroras of varying strength)
		const float r = HashNight(nightIdx, 9001u);
		const float active = SmoothStep(0.62f, 0.88f, r);
		scheduleFactor = nightFade * cloudFactor * active;
		break;
	}
	case 2: { // Snow / Cold Weather Only (snow weather OR high alpine elevation like Jacobstown / Mt Charleston)
		bool cold = IsSnowOrColdWeather(w0) || IsSnowOrColdWeather(w1);
		float elevFactor = SmoothStep(18500.0f, 23500.0f, TheRenderManager ? TheRenderManager->CameraPosition.z : 0.0f);
		float coldFactor = cold ? 1.0f : elevFactor;
		scheduleFactor = nightFade * cloudFactor * coldFactor;
		break;
	}
	case 3: // Always On (Preview — stays visible even during daytime for easy preset/color tuning)
		scheduleFactor = (std::max)(nightFade * cloudFactor, 0.85f);
		break;
	default:
		scheduleFactor = nightFade * cloudFactor;
		break;
	}

	effectiveIntensity = Settings.Intensity * scheduleFactor;
	if (effectiveIntensity <= 0.001f) {
		effectiveIntensity = 0.0f;
		Constants.Params0 = D3DXVECTOR4(0.0f, Settings.CurtainHeight, Settings.Scale, animTime);
		return;
	}

	// Resolve palette (0 Dynamic Night Cycle, 1 Skyrim Violet-Aqua, 2 Emerald Ribbon, 3 Nordic Teal, 4 Custom)
	AuroraPalette pal = {};
	if (Settings.Preset == 4) {
		pal.bot = Srgb3ToLin(Settings.BottomColorR, Settings.BottomColorG, Settings.BottomColorB);
		pal.mid = Srgb3ToLin(Settings.MidColorR, Settings.MidColorG, Settings.MidColorB);
		pal.top = Srgb3ToLin(Settings.TopColorR, Settings.TopColorG, Settings.TopColorB);
		pal.botWidth = 0.25f;
		pal.botBoost = 0.60f;
		pal.foldBoost = 0.78f;
		pal.curtainSharp = 4.2f;
		pal.ribbonSharp = 2.35f;
		pal.ribbonBias = 0.0f;
	} else if (Settings.Preset == 0) {
		// Smoothly breathe across Nordic Teal -> Emerald Ribbon -> Skyrim Violet-Aqua substorm peaks
		const AuroraPalette pTeal    = MakePalette(3);
		const AuroraPalette pEmerald = MakePalette(2);
		const AuroraPalette pViolet  = MakePalette(1);
		// Cycle driven smoothly by game hour + gentle real-time drift so previewing feels alive
		const float nightHours = (gameHour >= 12.0f) ? (gameHour - 18.0f) : (gameHour + 6.0f);
		const float phase = fmodf((std::max)(0.0f, nightHours * 0.22f) + animTime * 0.006f + nightSeed * 3.0f, 3.0f);
		if (phase < 1.0f)      pal = BlendPalette(pEmerald, pViolet, SmoothStep(0.0f, 1.0f, phase));
		else if (phase < 2.0f) pal = BlendPalette(pViolet,  pTeal,   SmoothStep(0.0f, 1.0f, phase - 1.0f));
		else                   pal = BlendPalette(pTeal,    pEmerald, SmoothStep(0.0f, 1.0f, phase - 2.0f));
	} else {
		pal = MakePalette(Settings.Preset);
	}

	const float ribbonMix = std::clamp(Settings.RibbonMix + pal.ribbonBias, 0.0f, 1.0f);
	const D3DXVECTOR2 jitterUV = (TheShaderManager->Effects.TAA)
		? TheShaderManager->Effects.TAA->DepthJitterUV()
		: D3DXVECTOR2(0.0f, 0.0f);

	Constants.Params0 = D3DXVECTOR4(effectiveIntensity, Settings.CurtainHeight, Settings.Scale, animTime);
	Constants.Params1 = D3DXVECTOR4(Settings.Striation, ribbonMix, (float)Settings.Steps, (float)(frame & 0xFFFFu));
	Constants.Params2 = D3DXVECTOR4(pal.botBoost, pal.foldBoost, nightSeed, 1.0f);
	Constants.BottomColor = D3DXVECTOR4(pal.bot.x, pal.bot.y, pal.bot.z, pal.botWidth);
	Constants.MidColor    = D3DXVECTOR4(pal.mid.x, pal.mid.y, pal.mid.z, pal.curtainSharp);
	Constants.TopColor    = D3DXVECTOR4(pal.top.x, pal.top.y, pal.top.z, pal.ribbonSharp);
	if ((bufWidth == 0 || bufHeight == 0) && Textures.BufferTexture) {
		D3DSURFACE_DESC bd = {};
		if (SUCCEEDED(Textures.BufferTexture->GetLevelDesc(0, &bd)) && bd.Width > 0 && bd.Height > 0) {
			bufWidth = bd.Width;
			bufHeight = bd.Height;
		}
	}
	Constants.Jitter      = D3DXVECTOR4(
		bufWidth  > 0 ? 1.0f / (float)bufWidth  : 1.0f / 960.0f,
		bufHeight > 0 ? 1.0f / (float)bufHeight : 1.0f / 540.0f,
		jitterUV.x, jitterUV.y);

	// Subtle night sky ambient wash tint (weighted toward core + lower edge, scaled gently for natural night grounding)
	if (Settings.AmbientStrength > 0.001f) {
		const D3DXVECTOR3 avgCol = pal.mid * 0.65f + pal.bot * 0.22f + pal.top * 0.13f;
		const float kAmbScale = 0.065f * std::clamp(effectiveIntensity, 0.0f, 2.5f) * Settings.AmbientStrength * nightFade;
		ambientTintLinear = avgCol * kAmbScale;
	}
}

bool AuroraEffect::CurrentAmbientTint(D3DXVECTOR3& outLinearRgb) const {
	if (!Enabled || effectiveIntensity <= 0.001f || Settings.AmbientStrength <= 0.001f) return false;
	if (ambientTintLinear.x + ambientTintLinear.y + ambientTintLinear.z <= 1.0e-5f) return false;
	outLinearRgb = ambientTintLinear;
	return true;
}

bool AuroraEffect::ExtRender(IDirect3DDevice9* Device, IDirect3DSurface9* RenderTarget, IDirect3DSurface9* RenderedSurface,
	UINT techniqueIndex, bool ClearRenderTarget, IDirect3DSurface9* SourceBuffer) {
	if (!DxvkCompute::PassesOnRect()) return false;
	if (ClearRenderTarget || techniqueIndex > 1) return false;

	ID3D9NvrExtSampler* ptSampler  = DxvkCompute::PointClamp();
	ID3D9NvrExtSampler* linSampler = DxvkCompute::LinearClamp();
	if (!ptSampler || !linSampler) return false;

	AuroraUniforms u = {};
	u.viewTransform       = TheRenderManager->viewMatrix;
	u.projectionTransform = TheRenderManager->projMatrix;
	u.params0             = Constants.Params0;
	u.params1             = Constants.Params1;
	u.params2             = Constants.Params2;
	u.params2.w           = TheRenderManager->CameraData.y;
	u.bottomColor         = Constants.BottomColor;
	u.midColor            = Constants.MidColor;
	u.topColor            = Constants.TopColor;
	const float sx = RenderRect::Active() ? RenderRect::ScaleX : 1.0f;
	const float sy = RenderRect::Active() ? RenderRect::ScaleY : 1.0f;
	u.renderScale         = D3DXVECTOR4(sx, sy, 1.0f / sx, 1.0f / sy);
	u.jitter              = Constants.Jitter;
	u.reciprocalResolution = D3DXVECTOR4(
		TheRenderManager->width > 0 ? 1.0f / (float)TheRenderManager->width : 0.0f,
		TheRenderManager->height > 0 ? 1.0f / (float)TheRenderManager->height : 0.0f,
		(float)TheRenderManager->width, (float)TheRenderManager->height);
	auto gmsIt = TheShaderManager->FindConstant("TESR_GameMultisample");
	u.gameMultisample = (gmsIt != TheShaderManager->ConstantsTable.end() && gmsIt->second)
		? *gmsIt->second : D3DXVECTOR4(1.0f, 0.0f, 0.0f, 0.0f);

	ID3D9NvrExtBuffer* ubo = ExtUniforms(extUniforms, &u, sizeof(u));
	if (!ubo) return false;

	AuroraPush push = {};

	if (techniqueIndex == 1) {
		// Technique 1: Half-res volumetric aurora march -> TESR_AuroraBuffer
		if (!extMarch.Tried) {
			extMarch.Tried = true;
			NVR_EXT_BINDING_DESC bindings[3] = {};
			bindings[0] = { 2, 0, NVR_EXT_BIND_UNIFORM_BUFFER, 0, NVR_EXT_VIEW_2D, FALSE, 0 };
			bindings[1].Type = NVR_EXT_BIND_SAMPLER; bindings[1].Slot = 0; bindings[1].PushOffset = 0;
			bindings[2].Type = NVR_EXT_BIND_SAMPLER; bindings[2].Slot = 1; bindings[2].PushOffset = 4;
			extMarch.Pipeline = DxvkCompute::CreateGraphicsPipeline("AuroraMarch", bindings, _countof(bindings), sizeof(AuroraPush), true);
		}
		if (!extMarch.Pipeline) return false;
		NVR_EXT_RESOURCE_BINDING res[3] = {};
		res[0].Slot = 0; res[0].Type = NVR_EXT_BIND_UNIFORM_BUFFER; res[0].pResource = ubo;
		res[1].Slot = 0; res[1].Type = NVR_EXT_BIND_SAMPLER;        res[1].pResource = ptSampler;
		res[2].Slot = 1; res[2].Type = NVR_EXT_BIND_SAMPLER;        res[2].pResource = linSampler;
		if (!ExtDrawTo(extMarch.Pipeline, &RenderTarget, 1, res, _countof(res), &push, sizeof(push))) return false;
		if (++ExtFrames == 1) Logger::Log("UNOFFICIAL Vegas Shaders DXVK: %s runs as Vulkan passes.", Name);
		return true;
	}

	// Technique 0: Full-res sky composite fallback
	IDirect3DBaseTexture9* depthTex = NamedTexture("TESR_DepthBuffer");
	if (!TheTextureManager->RenderedTexture || !depthTex || !Textures.BufferTexture) return false;
	IDirect3DBaseTexture9* skyCoverage = NamedTexture("TESR_SkyCoverage");
	if (!skyCoverage) skyCoverage = depthTex;
	if (!extComposite.Tried) {
		extComposite.Tried = true;
		NVR_EXT_BINDING_DESC bindings[7] = {};
		bindings[0] = { 1, 0, NVR_EXT_BIND_SAMPLED_IMAGE,  0, NVR_EXT_VIEW_2D, FALSE, 0 };
		bindings[1] = { 1, 1, NVR_EXT_BIND_SAMPLED_IMAGE,  1, NVR_EXT_VIEW_2D, FALSE, 0 };
		bindings[2] = { 1, 2, NVR_EXT_BIND_SAMPLED_IMAGE,  2, NVR_EXT_VIEW_2D, FALSE, 0 };
		bindings[3] = { 1, 3, NVR_EXT_BIND_SAMPLED_IMAGE,  3, NVR_EXT_VIEW_2D, FALSE, 0 };
		bindings[4] = { 2, 0, NVR_EXT_BIND_UNIFORM_BUFFER, 0, NVR_EXT_VIEW_2D, FALSE, 0 };
		bindings[5].Type = NVR_EXT_BIND_SAMPLER; bindings[5].Slot = 0; bindings[5].PushOffset = 0;
		bindings[6].Type = NVR_EXT_BIND_SAMPLER; bindings[6].Slot = 1; bindings[6].PushOffset = 4;
		extComposite.Pipeline = DxvkCompute::CreateGraphicsPipeline("AuroraComposite", bindings, _countof(bindings), sizeof(AuroraPush), true);
	}
	if (!extComposite.Pipeline) return false;
	NVR_EXT_RESOURCE_BINDING res[7] = {};
	res[0].Slot = 0; res[0].Type = NVR_EXT_BIND_SAMPLED_IMAGE;  res[0].pResource = TheTextureManager->RenderedTexture;
	res[1].Slot = 1; res[1].Type = NVR_EXT_BIND_SAMPLED_IMAGE;  res[1].pResource = depthTex;
	res[2].Slot = 2; res[2].Type = NVR_EXT_BIND_SAMPLED_IMAGE;  res[2].pResource = Textures.BufferTexture;
	res[3].Slot = 3; res[3].Type = NVR_EXT_BIND_SAMPLED_IMAGE;  res[3].pResource = skyCoverage;
	res[4].Slot = 0; res[4].Type = NVR_EXT_BIND_UNIFORM_BUFFER; res[4].pResource = ubo;
	res[5].Slot = 0; res[5].Type = NVR_EXT_BIND_SAMPLER;        res[5].pResource = ptSampler;
	res[6].Slot = 1; res[6].Type = NVR_EXT_BIND_SAMPLER;        res[6].pResource = linSampler;
	return ExtFullScreen(Device, RenderTarget, RenderedSurface, SourceBuffer, extComposite.Pipeline, res, _countof(res), &push, sizeof(push), true);
}

void AuroraEffect::RenderMarchBuffer(IDirect3DDevice9* Device) {
	if (!Device || !ShouldRender() || !Effect) return;
	if (!Textures.BufferSurface) RegisterTextures();
	if (!Textures.BufferSurface) return;

	static GpuTimer marchTimer("  Aurora march (half-res)");
	GpuProfileScope gpu(marchTimer, Device);
	const D3DXVECTOR4 savedScale = TAAEffect::RenderScaleConstant;
	TAAEffect::RenderScaleConstant = D3DXVECTOR4(1.0f, 1.0f, 1.0f, 1.0f);
	TheShaderManager->RenderEffectToRT(Textures.BufferSurface, this, false, 1);
	TAAEffect::RenderScaleConstant = savedScale;
	frame++;
	buffersFrame = TheFrameRateManager->FrameNumber;
}

void AuroraEffect::RenderBuffersForWorld(IDirect3DDevice9* Device) {
	if (!Device || !ShouldRender() || !Effect || !TheSettingManager->SettingsMain.Main.RenderEffects) return;
	if (buffersFrame == TheFrameRateManager->FrameNumber) return;
	if (!worldBufState && FAILED(Device->CreateStateBlock(D3DSBT_ALL, &worldBufState))) return;

	IDirect3DSurface9* oldTarget = nullptr;
	IDirect3DSurface9* oldDepth = nullptr;
	D3DVIEWPORT9 oldVP = {};
	Device->GetRenderTarget(0, &oldTarget);
	Device->GetDepthStencilSurface(&oldDepth);
	Device->GetViewport(&oldVP);
	worldBufState->Capture();

	Device->SetDepthStencilSurface(nullptr);
	Device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
	Device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
	Device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
	Device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
	Device->SetRenderState(D3DRS_STENCILENABLE, FALSE);
	Device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
	Device->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
	Device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
	Device->SetRenderState(D3DRS_CLIPPLANEENABLE, 0);
	Device->SetRenderState(D3DRS_COLORWRITEENABLE, 0xFu);
	Device->SetStreamSource(0, TheShaderManager->FrameVertex, 0, 5 * sizeof(float));
	Device->SetFVF(FrameFVF);

	RenderMarchBuffer(Device);

	Device->SetRenderTarget(0, oldTarget);
	Device->SetDepthStencilSurface(oldDepth);
	Device->SetViewport(&oldVP);
	if (oldTarget) oldTarget->Release();
	if (oldDepth) oldDepth->Release();
	worldBufState->Apply();
	SyncSamplerCache(Device);
}

void AuroraEffect::CompositeIntoWorldSky(IDirect3DDevice9* Device) {
	if (!Device || !ShouldRender() || !Effect || !TheSettingManager->SettingsMain.Main.RenderEffects) return;
	const UInt32 f = TheFrameRateManager->FrameNumber;
	if (buffersFrame != f || worldSkyFrame == f) return;
	D3DXHANDLE tech = TechniqueHandle(worldSkyCache, "WorldSky");
	if (!tech || !TheTextureManager || !TheTextureManager->RenderedSurface || !TheTextureManager->RenderedTexture || !Textures.BufferTexture) return;

	IDirect3DSurface9* rt0 = nullptr;
	IDirect3DSurface9* ds = nullptr;
	D3DSURFACE_DESC rtDesc = {}, renDesc = {};
	D3DVIEWPORT9 vp = {};
	if (FAILED(Device->GetRenderTarget(0, &rt0)) || !rt0 || FAILED(Device->GetDepthStencilSurface(&ds)) || !ds) {
		if (rt0) rt0->Release();
		if (ds) ds->Release();
		return;
	}
	const bool okDesc = rt0 != TheTextureManager->RenderedSurface &&
		SUCCEEDED(rt0->GetDesc(&rtDesc)) && SUCCEEDED(TheTextureManager->RenderedSurface->GetDesc(&renDesc)) &&
		SUCCEEDED(Device->GetViewport(&vp)) &&
		rtDesc.Width == TheRenderManager->width && rtDesc.Height == TheRenderManager->height &&
		rtDesc.MultiSampleType == D3DMULTISAMPLE_NONE &&
		renDesc.Width == rtDesc.Width && renDesc.Height == rtDesc.Height && renDesc.Format == rtDesc.Format &&
		vp.X == 0 && vp.Y == 0 && vp.Width > 0 && vp.Height > 0 && vp.Width <= rtDesc.Width && vp.Height <= rtDesc.Height;
	if (!okDesc || (!worldSkyState && FAILED(Device->CreateStateBlock(D3DSBT_ALL, &worldSkyState)))) {
		rt0->Release();
		ds->Release();
		return;
	}
	const RECT copyRect = { 0, 0, (LONG)vp.Width, (LONG)vp.Height };
	if (FAILED(Device->StretchRect(rt0, &copyRect, TheTextureManager->RenderedSurface, &copyRect, D3DTEXF_NONE))) {
		rt0->Release();
		ds->Release();
		return;
	}

	worldSkyState->Capture();
	Device->SetRenderTarget(0, rt0);
	Device->SetDepthStencilSurface(ds);
	Device->SetViewport(&vp);
	Device->SetStreamSource(0, TheShaderManager->FrameVertex, 0, 5 * sizeof(float));
	Device->SetFVF(FrameFVF);

	const bool reversed = TheRenderManager->IsReversedDepth();
	const D3DXVECTOR4 savedReflect = Constants.ReflectData;
	Constants.ReflectData = D3DXVECTOR4(1.0f, 1.0f / (float)vp.Width, 1.0f / (float)vp.Height, reversed ? 0.0f : 1.0f);

	Effect->SetTechnique(tech);
	SetCT();
	UINT passes = 0;
	if (SUCCEEDED(Effect->Begin(&passes, 0))) {
		Effect->BeginPass(0);
		Device->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
		Device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
		Device->SetRenderState(D3DRS_ZFUNC, reversed ? D3DCMP_GREATEREQUAL : D3DCMP_LESSEQUAL);
		Device->SetRenderState(D3DRS_STENCILENABLE, FALSE);
		Device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
		Device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
		Device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
		Device->SetRenderState(D3DRS_CLIPPLANEENABLE, 0);
		Device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
		Device->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
		Device->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE);
		static GpuTimer worldSkyTimer("  Aurora world sky (pre-particles)");
		GpuProfileScope gpu(worldSkyTimer, Device);
		Device->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2);
		Effect->EndPass();
		Effect->End();
		worldSkyFrame = f;
	}
	Constants.ReflectData = savedReflect;

	Device->SetRenderTarget(0, rt0);
	Device->SetDepthStencilSurface(ds);
	Device->SetViewport(&vp);
	worldSkyState->Apply();
	SyncSamplerCache(Device);
	rt0->Release();
	ds->Release();
}

void AuroraEffect::RenderAurora(IDirect3DDevice9* Device, IDirect3DSurface9* RenderTarget,
	IDirect3DSurface9* RenderedSurface, IDirect3DSurface9* SourceSurface) {
	if (!ShouldRender() || !Effect) return;
	const UInt32 f = TheFrameRateManager->FrameNumber;
	if (buffersFrame != f) RenderMarchBuffer(Device);
	const bool skyAlreadyDrawn = (worldSkyFrame == f) && !RtPathTrace::Replacing();
	if (skyAlreadyDrawn) return;
	Device->SetRenderTarget(0, RenderTarget);
	static GpuTimer compTimer("  Aurora composite (fallback)");
	GpuProfileScope gpu(compTimer, Device);
	Render(Device, RenderTarget, RenderedSurface, 0, false, SourceSurface);
}

bool AuroraEffect::ReflectionWanted() const {
	return Enabled && Effect && effectiveIntensity > 0.001f && Settings.WaterReflections > 0.001f &&
		TheShaderManager && TheShaderManager->GameState.isExterior && !TheShaderManager->GameState.isUnderwater;
}

void AuroraEffect::DrawIntoReflectionSurface(IDirect3DDevice9* Device, IDirect3DSurface9* target, IDirect3DSurface9* depth,
	const D3DXMATRIX& view, const D3DXMATRIX& proj) {
	if (!Device || !target || !depth || !ReflectionWanted()) return;
	const UInt32 f = TheFrameRateManager->FrameNumber;
	if (reflectDrawnFrame == f) return;
	D3DXHANDLE tech = TechniqueHandle(reflectTechCache, "WaterReflection");
	if (!tech) return;
	D3DSURFACE_DESC desc = {};
	if (FAILED(target->GetDesc(&desc)) || desc.Width == 0 || desc.Height == 0) return;
	if (!reflectState && FAILED(Device->CreateStateBlock(D3DSBT_ALL, &reflectState))) return;

	D3DXMATRIX rotation = view;
	rotation._41 = rotation._42 = rotation._43 = 0.0f;
	D3DXMATRIX viewProj;
	D3DXMatrixMultiply(&viewProj, &rotation, &proj);
	if (!D3DXMatrixInverse(&Constants.ReflectInvVP, nullptr, &viewProj)) return;

	const bool reversed = TheRenderManager->IsReversedDepth();
	Constants.ReflectData = D3DXVECTOR4(Settings.WaterReflections, 1.0f / (float)desc.Width, 1.0f / (float)desc.Height, reversed ? 0.0f : 1.0f);

	reflectState->Capture();
	IDirect3DSurface9* oldTarget = nullptr;
	IDirect3DSurface9* oldDepth = nullptr;
	Device->GetRenderTarget(0, &oldTarget);
	Device->GetDepthStencilSurface(&oldDepth);
	Device->SetRenderTarget(0, target);
	Device->SetDepthStencilSurface(depth);
	D3DVIEWPORT9 viewport = { 0, 0, desc.Width, desc.Height, 0.0f, 1.0f };
	Device->SetViewport(&viewport);
	Device->SetStreamSource(0, TheShaderManager->FrameVertex, 0, 5 * sizeof(float));
	Device->SetFVF(FrameFVF);

	Effect->SetTechnique(tech);
	SetCT();
	UINT passes = 0;
	if (SUCCEEDED(Effect->Begin(&passes, 0))) {
		Effect->BeginPass(0);
		Device->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
		Device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
		Device->SetRenderState(D3DRS_ZFUNC, reversed ? D3DCMP_GREATEREQUAL : D3DCMP_LESSEQUAL);
		Device->SetRenderState(D3DRS_STENCILENABLE, FALSE);
		Device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
		Device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
		Device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
		Device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);
		Device->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
		Device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
		Device->SetRenderState(D3DRS_CLIPPLANEENABLE, 0);
		Device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
		Device->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
		Device->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE);
		static GpuTimer reflTimer("  Aurora water reflection");
		GpuProfileScope gpu(reflTimer, Device);
		Device->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2);
		Effect->EndPass();
		Effect->End();
		reflectDrawnFrame = f;
	}

	Device->SetRenderTarget(0, oldTarget);
	Device->SetDepthStencilSurface(oldDepth);
	if (oldTarget) oldTarget->Release();
	if (oldDepth) oldDepth->Release();
	reflectState->Apply();
	SyncSamplerCache(Device);
}

void AuroraEffect::CaptureReflection(IDirect3DDevice9* Device) {
	if (reflectNoted || !ReflectionWanted() || !Device) return;
	reflectNoted = true;
	if (FAILED(Device->GetRenderTarget(0, &reflectTarget))) { reflectTarget = nullptr; return; }
	if (FAILED(Device->GetDepthStencilSurface(&reflectDepth))) reflectDepth = nullptr;
	if (FAILED(Device->GetTransform(D3DTS_VIEW, &reflectView)) ||
		FAILED(Device->GetTransform(D3DTS_PROJECTION, &reflectProj)) || !reflectDepth) {
		reflectTarget->Release(); reflectTarget = nullptr;
		if (reflectDepth) { reflectDepth->Release(); reflectDepth = nullptr; }
	}
}

void AuroraEffect::EndReflectionPass(IDirect3DDevice9* Device) {
	if (reflectTarget && reflectDepth) {
		DrawIntoReflectionSurface(Device, reflectTarget, reflectDepth, reflectView, reflectProj);
	}
	if (reflectTarget) { reflectTarget->Release(); reflectTarget = nullptr; }
	if (reflectDepth)  { reflectDepth->Release();  reflectDepth = nullptr; }
	reflectNoted = false;
}
