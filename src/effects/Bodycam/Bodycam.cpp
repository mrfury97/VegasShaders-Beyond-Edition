// UNOFFICIAL, testbed (2026-10-13): police body-camera look (Bodycam.h).

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "Bodycam.h"
#include "BodycamAudio.h"
#include "../../core/DxvkCompute.h"	// UNOFFICIAL 2026-10-25 (NVR DXVK)
#include "imgui.h"

// UNOFFICIAL 2026-10-13: the microphone's settings ([Shaders.Bodycam.Main] Mic...), handed to the audio filter every frame while
// Bodycam is on (BodycamAudio.h). Kept here, not in Bodycam.h (included everywhere).
static BodycamAudio::Settings MicSettings;

void BodycamEffect::RegisterConstants() {
	TheShaderManager->RegisterConstant("TESR_BodycamLens", &Constants.Lens);
	TheShaderManager->RegisterConstant("TESR_BodycamImage", &Constants.Image);
	TheShaderManager->RegisterConstant("TESR_BodycamNoise", &Constants.Noise);
	TheShaderManager->RegisterConstant("TESR_BodycamText", &Constants.Text);
	TheShaderManager->RegisterConstant("TESR_BodycamFrame", &Constants.Frame);
	TheShaderManager->RegisterConstant("TESR_BodycamMotion", &Constants.Motion);
	TheShaderManager->RegisterConstant("TESR_BodycamGrade", &Constants.Grade);
	TheShaderManager->RegisterConstant("TESR_BodycamVideo", &Constants.Video);
	TheShaderManager->RegisterConstant("TESR_BodycamAdapt", &Constants.Adapt);
	TheShaderManager->RegisterConstant("TESR_BodycamBody", &Constants.Body);
	TheShaderManager->RegisterConstant("TESR_BodycamFlash", &Constants.Flash);
	TheShaderManager->RegisterConstant("TESR_BodycamGlitch", &Constants.Glitch);
	TheShaderManager->RegisterConstant("TESR_BodycamOptics", &Constants.Optics);
	TheShaderManager->RegisterConstant("TESR_BodycamCodec", &Constants.Codec);
	TheShaderManager->RegisterConstant("TESR_BodycamSensor", &Constants.Sensor);
}

void BodycamEffect::RegisterTextures() {
	// Written on the CPU (WriteText), so a managed texture rather than a render target.
	if (FAILED(TheRenderManager->device->CreateTexture(TextWidth, TextHeight, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &TextTexture, NULL))) {
		Logger::Log("[ERROR] Bodycam: could not create the text texture");
		TextTexture = nullptr;
	}
	TheTextureManager->RegisterTexture("TESR_BodycamTextBuffer", (IDirect3DBaseTexture9**)&TextTexture);
	WriteText("", "");
	// UNOFFICIAL 2026-10-13: the measured brightness (two, read one / write the other) and the held video frame (a small stand-in
	// until the first frame is kept: Render makes it the picture's size and format).
	TheTextureManager->InitTexture("NVR_BodycamMeasure0", &MeasureTexture[0], &MeasureSurface[0], 1, 1, D3DFMT_A16B16G16R16F);
	TheTextureManager->InitTexture("NVR_BodycamMeasure1", &MeasureTexture[1], &MeasureSurface[1], 1, 1, D3DFMT_A16B16G16R16F);
	MeasureRead = MeasureTexture[0];
	TheTextureManager->RegisterTexture("TESR_BodycamExposureBuffer", (IDirect3DBaseTexture9**)&MeasureRead);
	TheTextureManager->InitTexture("TESR_BodycamHoldBuffer", &HoldTexture, &HoldSurface, 4, 4, D3DFMT_A8R8G8B8);
}

// Each effect's name, range, and the section it is read from per look (BodycamEffect::LookKey order).
namespace {
	struct LookSetting { const char* Name; float Min, Max; };
	const LookSetting LookSettings[BodycamEffect::LookKeys] = {
		{ "Fisheye", 0.0f, 1.0f }, { "FitEdges", 0.0f, 1.0f }, { "Border", 0.0f, 1.0f }, { "Fringe", 0.0f, 10.0f },
		{ "EdgeBlur", 0.0f, 2.0f }, { "LensBlur", 0.0f, 2.0f }, { "Vignette", 0.0f, 1.0f }, { "Sharpen", 0.0f, 3.0f },
		{ "Exposure", 0.5f, 3.0f }, { "Contrast", 0.5f, 2.0f }, { "Saturation", 0.0f, 2.0f }, { "Lift", 0.0f, 1.5f },
		{ "Cool", 0.0f, 1.0f }, { "Glow", 0.0f, 2.0f }, { "Grain", 0.0f, 2.0f }, { "Blocks", 0.0f, 1.0f },
		{ "MotionBlur", 0.0f, 3.0f }, { "LensDirt", 0.0f, 2.0f }, { "Tint", 0.0f, 1.0f }, { "Text", 0.0f, 1.0f },
		{ "VideoFps", 0.0f, 60.0f }, { "AutoExposure", 0.0f, 1.0f }, { "ExposureSpeed", 0.1f, 10.0f }, { "Breakup", 0.0f, 2.0f },
		{ "RollingShutter", 0.0f, 3.0f },
		{ "Bounce", 0.0f, 2.0f }, { "GunJolt", 0.0f, 3.0f }, { "Overload", 0.0f, 2.0f }, { "LowLight", 0.0f, 1.0f },
		{ "LightSmear", 0.0f, 2.0f }, { "Hiccups", 0.0f, 1.0f }, { "Autofocus", 0.0f, 2.0f },
		{ "NearBlur", 0.0f, 2.0f }, { "NearDistance", 30.0f, 300.0f }, { "VeilingGlare", 0.0f, 2.0f }, { "BorderShape", 0.0f, 1.0f },
		{ "ChromaSubsample", 0.0f, 1.0f }, { "MosquitoNoise", 0.0f, 1.0f }, { "ColumnNoise", 0.0f, 2.0f }, { "PFrameTrails", 0.0f, 1.0f },
		{ "Breathing", 0.0f, 2.0f }, { "CameraInertia", 0.0f, 2.0f }, { "ColourSplit", 0.0f, 5.0f },
	};
}

void BodycamEffect::UpdateSettings() {
	const char* section = "Shaders.Bodycam.Main";
	auto readLook = [](const char* lookSection, LookStruct& look) {
		for (int k = 0; k < LookKeys; k++)
			look.v[k] = std::clamp(TheSettingManager->GetSettingF(lookSection, LookSettings[k].Name), LookSettings[k].Min, LookSettings[k].Max);
	};
	readLook(section, Day);
	readLook("Shaders.Bodycam.Night", Night);
	readLook("Shaders.Bodycam.Interiors", Interiors);
	Constants.Text.y = std::clamp(TheSettingManager->GetSettingF(section, "TextSize"), 1.0f, 12.0f);	// one size for all
	OsdStyle = std::clamp(TheSettingManager->GetSettingI(section, "OsdStyle"), 0, 3);
	MinimalHud = TheSettingManager->GetSettingI(section, "MinimalHud") != 0;
	MinimalHudOpacity = std::clamp(TheSettingManager->GetSettingF(section, "MinimalHudOpacity"), 0.05f, 1.0f);
	MinimalHudAutoFade = TheSettingManager->GetSettingI(section, "MinimalHudAutoFade") != 0;
	MicSettings.Mix = std::clamp(TheSettingManager->GetSettingF(section, "Mic"), 0.0f, 1.0f);
	MicSettings.Bits = std::clamp(TheSettingManager->GetSettingF(section, "MicBits"), 0.0f, 16.0f);
	MicSettings.SampleRate = std::clamp(TheSettingManager->GetSettingF(section, "MicSampleRate"), 0.0f, 48000.0f);
	MicSettings.Compression = std::clamp(TheSettingManager->GetSettingF(section, "MicCompression"), 0.0f, 1.0f);
	MicSettings.GainDb = std::clamp(TheSettingManager->GetSettingF(section, "MicGain"), -24.0f, 24.0f);
	MicSettings.Tone = std::clamp(TheSettingManager->GetSettingF(section, "MicTone"), 0.0f, 1.0f);
	MicSettings.Hiss = std::clamp(TheSettingManager->GetSettingF(section, "MicHiss"), 0.0f, 1.0f);
	const float wide = TheSettingManager->GetSettingF(section, "WideView");
	WideView = wide >= 30.0f ? (std::min)(wide, 150.0f) : 0.0f;
}

void BodycamEffect::UpdateConstants() {
	// UNOFFICIAL 2026-10-13 (user: VideoFps did nothing): NVR updates every effect's constants twice a frame (before the world
	// and again before the post effects), and the clock ran at twice real time: VideoFps 30 behaved as 60, so nothing was
	// held below 60 fps (and the exposure, the bob and the hiccups ran twice as fast). Everything here now advances once a frame.
	static double lastFrameTime = -1.0;
	const double frameTime = TheFrameRateManager->Time;
	if (frameTime == lastFrameTime) return;	// the second call this frame: the constants are already set
	const double elapsed = lastFrameTime < 0.0 ? 0.016 : frameTime - lastFrameTime;
	lastFrameTime = frameTime;
	Clock += std::clamp(elapsed, 0.0, 0.1);
	Constants.Noise.z = (float)fmod(floor(Clock * 30.0), 4096.0);	// the noise changes 30 times a second, like video

	// The grade: indoors its own; outdoors day and night blended by the time of day (1 day, 0 night, smooth through dawn
	// and dusk), as VolumetricLight does.
	LookStruct look = Interiors;
	if (TheShaderManager->GameState.isExterior) {
		const float day = std::clamp(TheShaderManager->GameState.isDayTime, 0.0f, 1.0f);
		for (int k = 0; k < LookKeys; k++) look.v[k] = Night.v[k] + (Day.v[k] - Night.v[k]) * day;
	}
	// The bend moves a point at squared radius r2 (x scaled by the aspect ratio) out by (1 + k r2); the corners (r2 = a^2 + 1)
	// stay inside the image when the picture is zoomed in by as much. FitEdges 0: no zoom (black corners).
	const float lensAspect = (float)TheRenderManager->width / max((float)TheRenderManager->height, 1.0f);
	Constants.Lens.x = look.v[Fisheye] * 0.25f;
	Constants.Lens.y = 1.0f + look.v[FitEdges] * Constants.Lens.x * (lensAspect * lensAspect + 1.0f);
	Constants.Lens.z = look.v[Fringe];
	Constants.Lens.w = look.v[Vignette];
	Constants.Image.x = look.v[Sharpen];
	Constants.Image.y = look.v[Contrast];
	Constants.Image.z = look.v[Saturation];
	Constants.Image.w = look.v[Glow];
	Constants.Noise.x = look.v[Grain];
	Constants.Noise.y = look.v[Blocks];
	Constants.Noise.w = look.v[Tint];
	Constants.Text.x = look.v[Text];
	Constants.Frame.x = look.v[Border];
	Constants.Frame.y = look.v[EdgeBlur];
	Constants.Frame.z = look.v[Exposure];
	Constants.Frame.w = look.v[LensDirt];
	Constants.Motion.z = look.v[MotionBlur];
	Constants.Motion.w = look.v[Lift];
	Constants.Grade.x = look.v[Cool];
	Constants.Grade.y = look.v[LensBlur];

	// Motion blur: how far the picture moved since last frame, from the player's turn (as MotionBlur does), about 90 degrees
	// across the screen; half of it smeared (a 180 degree shutter), eased so a single jumpy frame does not flash.
	auto expAlpha = [](float dt, float tau) { return tau <= 1e-4f ? 1.0f : 1.0f - expf(-dt / tau); };
	float yaw = D3DXToDegree(Player->rot.z), pitch = D3DXToDegree(Player->rot.x);
	float dYaw = 0.0f, dPitch = 0.0f;
	if (HaveLast) {
		dYaw = fmodf(yaw - LastYaw + 540.0f, 360.0f) - 180.0f;	// the short way round
		dPitch = pitch - LastPitch;
		if (fabsf(dYaw) > 45.0f || fabsf(dPitch) > 45.0f) { dYaw = 0.0f; dPitch = 0.0f; }
	}
	LastYaw = yaw; LastPitch = pitch; HaveLast = true;
	const float dt = (float)std::clamp(elapsed, 0.002, 0.1);
	const float aspect = (float)TheRenderManager->width / max((float)TheRenderManager->height, 1.0f);
	D3DXVECTOR2 moved(std::clamp(dYaw / 90.0f, -0.08f, 0.08f), std::clamp(dPitch / 90.0f * aspect, -0.08f, 0.08f));
	moved *= 0.5f * Constants.Motion.z;
	const float motionAlpha = expAlpha(dt, 0.04f);
	Constants.Motion.x += (moved.x - Constants.Motion.x) * motionAlpha;
	Constants.Motion.y += (moved.y - Constants.Motion.y) * motionAlpha;

	// UNOFFICIAL 2026-10-13: how fast the view moves (turning: screens a second; running: units a second), for the compression
	// breaking down and the rolling shutter. Rises at once, falls over about a third of a second (the encoder catches up).
	const D3DXVECTOR3 pos(Player->pos.x, Player->pos.y, Player->pos.z);
	D3DXVECTOR3 step = pos - LastPos;
	LastPos = pos;
	const float run = D3DXVec3Length(&step) / dt;
	const D3DXVECTOR2 turnPerSecond(std::clamp(dYaw / 90.0f / dt, -8.0f, 8.0f), std::clamp(dPitch / 90.0f * aspect / dt, -8.0f, 8.0f));	// picture widths a second
	SmoothTurn1 += (turnPerSecond - SmoothTurn1) * expAlpha(dt, 0.045f);
	SmoothTurn2 += (SmoothTurn1 - SmoothTurn2) * expAlpha(dt, 0.055f);
	const float level = std::clamp(D3DXVec2Length(&SmoothTurn2) * 0.5f + (run < 2000.0f ? run / 600.0f : 0.0f), 0.0f, 1.5f);
	MotionLevel = level > MotionLevel ? level : MotionLevel + (level - MotionLevel) * expAlpha(dt, 0.30f);
	Constants.Video.x = look.v[Breakup] * MotionLevel;
	// Rolling shutter: the sensor reads its rows top to bottom over most of a video frame (about 30 ms), so while the view turns
	// each row shows the scene a little later: upright lines lean, and a fast tilt squashes or stretches the picture.
	const float readout = 0.03f * look.v[RollingShutter];
	Constants.Video.y = std::clamp(SmoothTurn2.x * readout, -0.15f, 0.15f);
	Constants.Video.z = std::clamp(SmoothTurn2.y * readout, -0.15f, 0.15f);
	// Auto exposure: how strongly it lags, and how fast it follows (the measure pass, Render).
	Constants.Adapt.x = look.v[AutoExposure];
	Constants.Adapt.y = dt;
	Constants.Adapt.z = look.v[ExposureSpeed];
	Constants.Adapt.w = MeasureValid ? 1.0f : 0.0f;
	VideoFrameRate = look.v[VideoFps];

	Constants.Optics = D3DXVECTOR4(look.v[NearBlur], look.v[NearDistance], look.v[VeilingGlare], look.v[BorderShape]);
	Constants.Codec = D3DXVECTOR4(look.v[ChromaSubsample], look.v[MosquitoNoise], look.v[ColourSplit], 0.0f);
	Constants.Sensor.x = look.v[ColumnNoise];
	Constants.Sensor.y = look.v[PFrameTrails];
	Constants.Sensor.w = MotionLevel;

	// UNOFFICIAL 2026-10-13: the chest mount (picture only: the aim is untouched). Steps from the speed over the ground: the
	// picture sways side to side once a stride and dips at each step, rolling a little with it; it also leans into turns.
	const float ground = run < 2000.0f ? sqrtf(step.x * step.x + step.y * step.y) / dt : 0.0f;
	const float moving = std::clamp(ground / 300.0f, 0.0f, 1.0f);
	StepAmount += ((ground > 15.0f ? moving : 0.0f) - StepAmount) * expAlpha(dt, 0.25f);
	StepPhase = fmodf(StepPhase + dt * (ground > 15.0f ? 0.45f + ground / 450.0f : 0.0f), 1.0f);	// strides a second
	const float bob = look.v[Bounce] * StepAmount, stride = StepPhase * 6.2831853f;
	const D3DXVECTOR3 steps(sinf(stride) * 0.004f * bob, (0.5f - 0.5f * cosf(stride * 2.0f)) * 0.006f * bob, sinf(stride) * 0.012f * bob);
	TurnRoll += (std::clamp(-SmoothTurn2.x * 0.02f, -0.03f, 0.03f) * look.v[Bounce] - TurnRoll) * expAlpha(dt, 0.16f);

	// Idle chest breathing drift + silky 2nd-order damped turn inertia.
	const float idleWeight = 1.0f - std::clamp(StepAmount * 0.7f, 0.0f, 1.0f);
	const float breathAmp = look.v[Breathing] * idleWeight;
	const float breathX = (sinf((float)Clock * 0.57f + 1.1f) * 0.6f + cosf((float)Clock * 1.13f) * 0.4f) * 0.0014f * breathAmp;
	const float breathY = (sinf((float)Clock * 1.63f) * 0.7f + sinf((float)Clock * 0.71f) * 0.3f) * 0.0022f * breathAmp;
	const float breathRoll = sinf((float)Clock * 0.83f + 0.4f) * 0.0032f * breathAmp;

	const float ci = look.v[CameraInertia];
	if (ci > 0.0f) {
		const D3DXVECTOR3 target(
			std::clamp(-SmoothTurn2.x * 0.0075f, -0.014f, 0.014f) * ci,
			std::clamp(-SmoothTurn2.y * 0.0075f, -0.014f, 0.014f) * ci,
			std::clamp(-SmoothTurn2.x * 0.020f, -0.025f, 0.025f) * ci);
		const float wi = 6.2831853f * 3.8f;	// 3.8 Hz weighted human glide
		const float zeta = 0.72f;
		for (float left = dt; left > 0.0f; left -= 1.0f / 120.0f) {
			const float h = (std::min)(left, 1.0f / 120.0f);
			InertiaVel += ((target - Inertia) * (wi * wi) - InertiaVel * (2.0f * zeta * wi)) * h;
			Inertia += InertiaVel * h;
		}
		Inertia.x = std::clamp(Inertia.x, -0.016f, 0.016f);
		Inertia.y = std::clamp(Inertia.y, -0.016f, 0.016f);
		Inertia.z = std::clamp(Inertia.z, -0.03f, 0.03f);
	}
	else {
		Inertia = D3DXVECTOR3(0.0f, 0.0f, 0.0f);
		InertiaVel = D3DXVECTOR3(0.0f, 0.0f, 0.0f);
	}

	// Gunfire: shots seen as the ammo count dropping (the same ammo; at most a few at once: not a drop of the whole stack).
	int shots = 0;
	InventoryChanges::EntryData* ammo = Player->process ? ((MiddleHighProcess*)Player->process)->ammoInfo : nullptr;
	if (ammo && ammo->type) {
		if (ammo->type == AmmoType && AmmoCount >= 0 && ammo->countDelta < AmmoCount && AmmoCount - ammo->countDelta <= 10)
			shots = AmmoCount - ammo->countDelta;
		AmmoType = ammo->type;
		AmmoCount = ammo->countDelta;
	}
	else { AmmoType = nullptr; AmmoCount = -1; }
	// Each shot jolts the mount (a spring: kicked, rings once, settles) and the muzzle flash overloads the sensor; the auto
	// exposure then pulls the picture down for a moment.
	if (shots > 0) {
		const float j = look.v[GunJolt];
		JoltSpeed += D3DXVECTOR3(((rand() % 1000) / 1000.0f - 0.5f) * 0.25f, -0.35f - (rand() % 1000) / 4000.0f, ((rand() % 1000) / 1000.0f - 0.5f) * 0.6f) * j;
		if (look.v[Overload] > 0.0f) { FlashNow = 1.0f; DipNow = 1.0f; }
	}
	const float w0 = 6.2831853f * 7.0f;	// 7 Hz
	for (float left = dt; left > 0.0f; left -= 1.0f / 120.0f) {
		const float h = (std::min)(left, 1.0f / 120.0f);
		JoltSpeed += (-Jolt * (w0 * w0) - JoltSpeed * (2.0f * 0.35f * w0)) * h;
		Jolt += JoltSpeed * h;
	}
	FlashNow *= expf(-dt / 0.06f);
	DipNow *= expf(-dt / 0.4f);
	Constants.Body.x = steps.x + Jolt.x + breathX + Inertia.x;
	Constants.Body.y = steps.y + Jolt.y + breathY + Inertia.y;
	Constants.Body.z = steps.z + TurnRoll + Jolt.z + breathRoll + Inertia.z;
	Constants.Body.w = 1.0f + look.v[Bounce] * 0.035f + look.v[GunJolt] * 0.02f + look.v[Breathing] * 0.006f + look.v[CameraInertia] * 0.022f;	// zoomed in enough that no edge shows
	Constants.Flash.x = FlashNow * look.v[Overload];
	Constants.Flash.y = (std::max)(DipNow - FlashNow, 0.0f) * look.v[Overload];
	Constants.Flash.z = look.v[LowLight];
	Constants.Flash.w = look.v[LightSmear];

	// Encoder hiccups: now and then (more often while the view moves) a frozen picture (a dropped or repeated frame) or a short
	// burst of broken blocks.
	const float hiccups = look.v[Hiccups];
	FreezeLeft = (std::max)(FreezeLeft - dt, 0.0f);
	GlitchLeft = (std::max)(GlitchLeft - dt, 0.0f);
	if (hiccups > 0.0f) {
		HiccupWait -= dt * (1.0f + MotionLevel * 2.0f);
		if (HiccupWait <= 0.0f) {
			if (rand() % 2) FreezeLeft = 0.07f + (rand() % 1000) / 1000.0f * 0.15f;
			else { GlitchLeft = 0.1f + (rand() % 1000) / 1000.0f * 0.25f; Constants.Glitch.y = (float)(rand() % 997); }
			const float mean = 20.0f + (3.0f - 20.0f) * hiccups;	// seconds between hiccups on average
			HiccupWait = -logf((std::max)((rand() % 1000 + 1) / 1001.0f, 1e-3f)) * mean;
		}
	}
	else { FreezeLeft = GlitchLeft = 0.0f; }
	Constants.Glitch.x = GlitchLeft > 0.0f ? 0.5f + 0.5f * hiccups : 0.0f;
	Constants.Glitch.z = look.v[Autofocus];
	Constants.Glitch.w = hiccups;

	// The timestamp: the game's date and clock; the seconds run in real time (the game clock runs 30 times faster, so its
	// seconds would blur).
	TimeGlobals* time = TimeGlobals::Get();
	int year = 2281, month = 10, day = 1, hour = 0, minute = 0;
	if (time && time->GameYear && time->GameMonth && time->GameDay && time->GameHour) {
		year = (int)time->GameYear->data;
		month = (int)time->GameMonth->data + 1;	// the game counts months from 0
		day = (int)time->GameDay->data;
		const float h = fmodf(time->GameHour->data, 24.0f);
		hour = (int)h;
		minute = std::clamp((int)((h - hour) * 60.0f), 0, 59);
	}
	const int second = (int)fmod(Clock, 60.0);
	const char recDot = (((int)Clock) & 1) == 0 ? '*' : ' ';
	char line1[65], line2[65];
	const int y = year, m = std::clamp(month, 1, 12), d = std::clamp(day, 1, 31);
	if (OsdStyle == 0) {
		std::snprintf(line1, sizeof(line1), "%04d-%02d-%02d T%02d:%02d:%02dZ", y, m, d, hour, minute, second);
		std::snprintf(line2, sizeof(line2), "NCR BODY CAM X117");
	}
	else if (OsdStyle == 2) {
		std::snprintf(line1, sizeof(line1), "%c REC  %04d-%02d-%02d T%02d:%02d:%02dZ", recDot, y, m, d, hour, minute, second);
		std::snprintf(line2, sizeof(line2), "AXON BODY 3  X81047291");
	}
	else if (OsdStyle == 3) {
		std::snprintf(line1, sizeof(line1), "%c REC  %04d-%02d-%02d %02d:%02d:%02d", recDot, y, m, d, hour, minute, second);
		std::snprintf(line2, sizeof(line2), "VAULT-TEC PIP-CAM MK4  BAT 92%%");
	}
	else {
		std::snprintf(line1, sizeof(line1), "%c REC  %04d-%02d-%02d %02d:%02d:%02dZ", recDot, y, m, d, hour, minute, second);
		std::snprintf(line2, sizeof(line2), MicSettings.Mix > 0.05f ? "NCR-CAM X117  MIC  BAT 84%%" : "NCR-CAM X117  BAT 84%%");
	}
	if (strcmp(line1, Shown[0]) || strcmp(line2, Shown[1])) WriteText(line1, line2);
}

// A 3 x 5 font: five rows of three pixels each ('#' lit), for the characters the timestamp uses.
static const char* Glyph(char c) {
	switch (c) {
	case '0': return "###" "#.#" "#.#" "#.#" "###";
	case '1': return ".#." "##." ".#." ".#." "###";
	case '2': return "###" "..#" "###" "#.." "###";
	case '3': return "###" "..#" "###" "..#" "###";
	case '4': return "#.#" "#.#" "###" "..#" "..#";
	case '5': return "###" "#.." "###" "..#" "###";
	case '6': return "###" "#.." "###" "#.#" "###";
	case '7': return "###" "..#" ".#." ".#." ".#.";
	case '8': return "###" "#.#" "###" "#.#" "###";
	case '9': return "###" "#.#" "###" "..#" "###";
	case '-': return "..." "..." "###" "..." "...";
	case ':': return "..." ".#." "..." ".#." "...";
	case '.': return "..." "..." "..." "..." ".#.";
	case '/': return "..#" "..#" ".#." "#.." "#..";
	case '%': return "#.#" "..#" ".#." "#.." "#.#";
	case '*': return "..." ".#." "###" ".#." "...";
	case 'A': return ".#." "#.#" "###" "#.#" "#.#";
	case 'B': return "##." "#.#" "##." "#.#" "##.";
	case 'C': return ".##" "#.." "#.." "#.." ".##";
	case 'D': return "##." "#.#" "#.#" "#.#" "##.";
	case 'E': return "###" "#.." "##." "#.." "###";
	case 'F': return "###" "#.." "##." "#.." "#..";
	case 'G': return ".##" "#.." "#.#" "#.#" ".##";
	case 'H': return "#.#" "#.#" "###" "#.#" "#.#";
	case 'I': return "###" ".#." ".#." ".#." "###";
	case 'J': return "..#" "..#" "..#" "#.#" "###";
	case 'K': return "#.#" "#.#" "##." "#.#" "#.#";
	case 'L': return "#.." "#.." "#.." "#.." "###";
	case 'M': return "#.#" "###" "###" "#.#" "#.#";
	case 'N': return "##." "#.#" "#.#" "#.#" "#.#";
	case 'O': return ".#." "#.#" "#.#" "#.#" ".#.";
	case 'P': return "##." "#.#" "##." "#.." "#..";
	case 'Q': return ".#." "#.#" "#.#" ".##" "..#";
	case 'R': return "##." "#.#" "##." "#.#" "#.#";
	case 'S': return ".##" "#.." ".#." "..#" "##.";
	case 'T': return "###" ".#." ".#." ".#." ".#.";
	case 'U': return "#.#" "#.#" "#.#" "#.#" "###";
	case 'V': return "#.#" "#.#" "#.#" ".#." ".#.";
	case 'W': return "#.#" "#.#" "###" "###" "#.#";
	case 'X': return "#.#" "#.#" ".#." "#.#" "#.#";
	case 'Y': return "#.#" "#.#" ".#." ".#." ".#.";
	case 'Z': return "###" "..#" ".#." "#.." "###";
	default: return nullptr;	// a space, or a character the font lacks
	}
}

// Draws the two lines into the text texture (warm off-white or red REC dot, alpha = lit), right-aligned: each character a 4 x 6 cell (3 x 5 glyph and a
// gap), line 2 under line 1. Text.z / Text.w: the size of the block the shader shows (texels).
void BodycamEffect::WriteText(const char* line1, const char* line2) {
	strncpy_s(Shown[0], line1, 64);
	strncpy_s(Shown[1], line2, 64);
	const int columns = (int)max(strlen(Shown[0]), strlen(Shown[1]));
	Constants.Text.z = (float)max(columns * 4 - 1, 1);
	Constants.Text.w = (float)TextHeight - 1.0f;
	if (!TextTexture) return;
	D3DLOCKED_RECT locked;
	if (FAILED(TextTexture->LockRect(0, &locked, NULL, 0))) return;
	for (int y = 0; y < TextHeight; y++) memset((char*)locked.pBits + y * locked.Pitch, 0, TextWidth * 4);
	for (int line = 0; line < 2; line++) {
		const char* text = Shown[line];
		const int length = (int)strlen(text);
		const int start = (columns - length) * 4;	// right-aligned
		for (int i = 0; i < length; i++) {
			const char* g = Glyph(text[i]);
			if (!g) continue;
			const DWORD color = (text[i] == '*') ? 0xFFFF2424u : 0xFFEBEBE6u;
			for (int gy = 0; gy < 5; gy++) for (int gx = 0; gx < 3; gx++) {
				if (g[gy * 3 + gx] != '#') continue;
				const int x = start + i * 4 + gx, y = line * 6 + gy;
				if (x < TextWidth && y < TextHeight) ((DWORD*)((char*)locked.pBits + y * locked.Pitch))[x] = color;
			}
		}
	}
	TextTexture->UnlockRect(0);
}

// UNOFFICIAL 2026-10-13: before the picture, the brightness measure (technique 1: the picture's brightness now, and the camera's
// exposure following it slowly); then the picture, unless the video frame shown is still the held one (VideoFps): then the
// shader shows that frame again. After drawing a new video frame, it is kept.
void BodycamEffect::Render(IDirect3DDevice9* Device, IDirect3DSurface9* RenderTarget, IDirect3DSurface9* RenderedSurface, UINT techniqueIndex,
	bool ClearRenderTarget, IDirect3DSurface9* SourceBuffer) {
	if (!Enabled || !Effect) { EffectRecord::Render(Device, RenderTarget, RenderedSurface, techniqueIndex, ClearRenderTarget, SourceBuffer); return; }
	const double wall = TheFrameRateManager->Time;	// (2026-12-09 audit) the wall clock: the effect's own clock stops while it is off
	const bool stale = LastRender < 0.0 || wall - LastRender > 0.25;	// a menu, a load, switched off and on: start again
	LastRender = wall;
	if (stale) { HoldValid = false; MeasureValid = false; }

	if ((Constants.Adapt.x > 0.0f || Constants.Glitch.z > 0.0f) && MeasureSurface[0] && MeasureSurface[1]) {
		const int write = 1 - MeasureIndex;
		MeasureRead = MeasureTexture[MeasureIndex];			// last frame's, read by the measure pass
		Constants.Adapt.w = MeasureValid ? 1.0f : 0.0f;
		Device->SetRenderTarget(0, MeasureSurface[write]);
		EffectRecord::Render(Device, MeasureSurface[write], MeasureSurface[write], 1, false, MeasureSurface[write]);
		Device->SetRenderTarget(0, RenderTarget);
		MeasureIndex = write;
		MeasureRead = MeasureTexture[write];				// this frame's, read by the picture
		MeasureValid = true;
		Constants.Adapt.w = 1.0f;
	}
	else MeasureValid = false;

	const double tick = VideoFrameRate >= 1.0f ? floor(Clock * VideoFrameRate) : -1.0;
	// (A hiccup's frozen picture: the last kept frame shown again; a frame is kept every frame while hiccups are on.)
	const bool hold = HoldValid && ((VideoFrameRate >= 1.0f && tick == HoldTick) || FreezeLeft > 0.0f);
	Constants.Video.w = hold ? 1.0f : 0.0f;
	Constants.Sensor.z = HoldValid ? 1.0f : 0.0f;
	// UNOFFICIAL 2026-10-13, diagnostic (user: VideoFps does not seem to work): every 5 s while it is on (8 times), how many
	// frames were drawn and held, the game's frame rate, and where the kept frame came from.
	static int drawnCount = 0, heldCount = 0, reports = 0;
	static double reportStart = -1.0;
	static const char* source = "none";
	if (VideoFrameRate >= 1.0f && reports < 8) {
		if (reportStart < 0.0) reportStart = Clock;
		(hold ? heldCount : drawnCount)++;
		if (Clock - reportStart >= 5.0) {
			Logger::Log("UNOFFICIAL Bodycam video: %d drawn, %d held in %.1f s (game %.0f fps, video %.0f fps); kept frame from %s, chain %s",
				drawnCount, heldCount, Clock - reportStart, (drawnCount + heldCount) / (Clock - reportStart), VideoFrameRate, source,
				TheShaderManager->Chain.IsActive() ? "on" : "off");
			drawnCount = heldCount = 0; reportStart = Clock; reports++;
		}
	}
	EffectRecord::Render(Device, RenderTarget, RenderedSurface, 0, ClearRenderTarget, SourceBuffer);
	if (hold) return;
	if (VideoFrameRate < 1.0f && Constants.Glitch.w <= 0.0f && Constants.Sensor.y <= 0.0f) { HoldValid = false; return; }

	// Keep the new video frame: where the picture went (the chain's current image, the game target if Bodycam drew straight
	// into it, or the target on the old path).
	FrameChain& chain = TheShaderManager->Chain;
	IDirect3DSurface9* result = !chain.IsActive() ? RenderTarget : chain.IsDirectFinal(this) ? chain.FinalSurface() : TheTextureManager->RenderedSurface;
	source = !chain.IsActive() ? "the target (no chain)" : chain.IsDirectFinal(this) ? "the game target (direct final)" :
		result == RenderedSurface ? "the chain's current image (same as the input!)" : "the chain's current image";
	D3DSURFACE_DESC desc;
	if (!result || FAILED(result->GetDesc(&desc))) { HoldValid = false; return; }
	if (!HoldSurface || desc.Width != HoldDesc.Width || desc.Height != HoldDesc.Height || desc.Format != HoldDesc.Format) {
		if (HoldSurface) { HoldSurface->Release(); HoldSurface = nullptr; }
		if (HoldTexture) { HoldTexture->Release(); HoldTexture = nullptr; }
		if (FAILED(Device->CreateTexture(desc.Width, desc.Height, 1, D3DUSAGE_RENDERTARGET, desc.Format, D3DPOOL_DEFAULT, &HoldTexture, NULL))) {
			HoldTexture = nullptr;
			Logger::Log("[ERROR] Bodycam: could not create the held video frame (%ux%u, format %u)", desc.Width, desc.Height, (unsigned)desc.Format);
			HoldDesc = {};
			HoldValid = false;
			return;
		}
		HoldTexture->GetSurfaceLevel(0, &HoldSurface);
		HoldDesc = desc;
		Logger::Log("UNOFFICIAL Bodycam: video frames held at %ux%u, format %u", desc.Width, desc.Height, (unsigned)desc.Format);
	}
	HoldValid = SUCCEEDED(Device->StretchRect(result, NULL, HoldSurface, NULL, D3DTEXF_NONE));
	HoldTick = tick;
}

// UNOFFICIAL 2026-10-25 (NVR DXVK): the two passes as Bodycam.frag and BodycamMeasure.frag (EffectRecord::ExtFullScreen; the frame
// chain, the direct final write and the copies are its). The textures and constants are those the D3D9 techniques read. The
// picture reads the hold frame, the text and the measure as they are at this moment, as the D3D9 pass does.
bool BodycamEffect::ExtRender(IDirect3DDevice9* Device, IDirect3DSurface9* RenderTarget, IDirect3DSurface9* RenderedSurface, UINT techniqueIndex,
	bool ClearRenderTarget, IDirect3DSurface9* SourceBuffer) {
	IDirect3DTexture9* depth = TheShaderManager->Effects.CombineDepth ? TheShaderManager->Effects.CombineDepth->Textures.CombinedDepthTexture : nullptr;
	if (techniqueIndex == 1) {
		struct Push { D3DXVECTOR4 adapt; UInt32 linearIndex; UInt32 pointIndex; } push = {};
		push.adapt = Constants.Adapt;
		IDirect3DBaseTexture9* textures[] = { TheTextureManager->RenderedTexture, MeasureRead, depth };
		return ExtTwoSamplers(Device, RenderTarget, RenderedSurface, SourceBuffer, extMeasure, "BodycamMeasure", textures, _countof(textures), &push, sizeof(push), 16);
	}
	if (techniqueIndex != 0) return false;
	struct BodycamUniforms {
		D3DXVECTOR4 reciprocal, cameraData, lens, image, noise, text, frame, motion, grade, video, adapt, body, flash, glitch, optics, codec, sensor;
	};
	static_assert(sizeof(BodycamUniforms) == 272, "Bodycam.frag UBO size");
	BodycamUniforms uniforms = {};
	uniforms.reciprocal = TheShaderManager->ShaderConst.ReciprocalResolution;
	auto camIt = TheShaderManager->FindConstant("TESR_CameraData");
	uniforms.cameraData = (camIt != TheShaderManager->ConstantsTable.end() && camIt->second)
		? *camIt->second
		: D3DXVECTOR4(1.0f, 283840.0f, 0.0f, 0.0f);
	uniforms.lens = Constants.Lens;
	uniforms.image = Constants.Image;
	uniforms.noise = Constants.Noise;
	uniforms.text = Constants.Text;
	uniforms.frame = Constants.Frame;
	uniforms.motion = Constants.Motion;
	uniforms.grade = Constants.Grade;
	uniforms.video = Constants.Video;
	uniforms.adapt = Constants.Adapt;
	uniforms.body = Constants.Body;
	uniforms.flash = Constants.Flash;
	uniforms.glitch = Constants.Glitch;
	uniforms.optics = Constants.Optics;
	uniforms.codec = Constants.Codec;
	uniforms.sensor = Constants.Sensor;
	ID3D9NvrExtBuffer* ubo = ExtUniforms(extUniforms, &uniforms, sizeof(uniforms));
	if (!ubo) return false;
	struct Push {
		UInt32 linearIndex, pointIndex;	// the sampler heap indices: the extension fills them in
	} push = {};
	IDirect3DBaseTexture9* textures[] = { TheTextureManager->RenderedTexture, TextTexture, HoldTexture, MeasureRead, depth };
	return ExtTwoSamplers(Device, RenderTarget, RenderedSurface, SourceBuffer, extPass, "Bodycam", textures, _countof(textures), &push, sizeof(push), 0, ubo);
}

bool BodycamEffect::ExtTwoSamplers(IDirect3DDevice9* Device, IDirect3DSurface9* RenderTarget, IDirect3DSurface9* RenderedSurface, IDirect3DSurface9* SourceBuffer,
	ExtPass& pass, const char* spvName, IDirect3DBaseTexture9* const* textures, UINT count, const void* push, UINT pushSize, UINT samplerPushOffset,
	ID3D9NvrExtBuffer* uniforms) {
	if (!pass.Tried) {
		pass.Tried = true;
		NVR_EXT_BINDING_DESC bindings[8] = {};
		UINT bCount = 0;
		for (UINT i = 0; i < count; i++, bCount++) {
			bindings[bCount].Set = 1; bindings[bCount].Binding = i; bindings[bCount].Type = NVR_EXT_BIND_SAMPLED_IMAGE; bindings[bCount].Slot = i; bindings[bCount].ViewType = NVR_EXT_VIEW_2D;
		}
		if (uniforms) {
			bindings[bCount].Set = 2; bindings[bCount].Binding = 0; bindings[bCount].Type = NVR_EXT_BIND_UNIFORM_BUFFER; bindings[bCount].Slot = 0; bCount++;
		}
		bindings[bCount].Type = NVR_EXT_BIND_SAMPLER; bindings[bCount].Slot = 0; bindings[bCount].PushOffset = samplerPushOffset; bCount++;
		bindings[bCount].Type = NVR_EXT_BIND_SAMPLER; bindings[bCount].Slot = 1; bindings[bCount].PushOffset = samplerPushOffset + 4; bCount++;
		pass.Pipeline = DxvkCompute::CreateGraphicsPipeline(spvName, bindings, bCount, pushSize, true);
	}
	ID3D9NvrExtSampler* linear = DxvkCompute::LinearClamp();
	ID3D9NvrExtSampler* point = DxvkCompute::PointClamp();
	if (!pass.Pipeline || !linear || !point) return false;
	NVR_EXT_RESOURCE_BINDING resources[8] = {};
	UINT rCount = 0;
	for (UINT i = 0; i < count; i++, rCount++) {
		if (!textures[i]) return false;
		resources[rCount].Slot = i; resources[rCount].Type = NVR_EXT_BIND_SAMPLED_IMAGE; resources[rCount].pResource = textures[i];
	}
	if (uniforms) {
		resources[rCount].Slot = 0; resources[rCount].Type = NVR_EXT_BIND_UNIFORM_BUFFER; resources[rCount].pResource = uniforms; rCount++;
	}
	resources[rCount].Slot = 0; resources[rCount].Type = NVR_EXT_BIND_SAMPLER; resources[rCount].pResource = linear; rCount++;
	resources[rCount].Slot = 1; resources[rCount].Type = NVR_EXT_BIND_SAMPLER; resources[rCount].pResource = point; rCount++;
	return ExtFullScreen(Device, RenderTarget, RenderedSurface, SourceBuffer, pass.Pipeline, resources, rCount, push, pushSize);
}

// UNOFFICIAL 2026-10-13 (user: the wide view as an option): [Shaders.Bodycam.Main] WideView, the world's field of view while
// Bodycam is on (a body camera sees much wider than the game). Eased in and out; left to the game while aiming (its zoom) and in
// menus; the game's own value back when Bodycam or WideView goes off. Only the live value is changed, never the game's INI
// settings, so nothing can be saved with it. Not while [Main.CameraMode] sets its own.
void BodycamEffect::ApplyWideView() {
	static bool widened = false;
	static float before = 0.0f, current = 0.0f;
	BodycamEffect* cam = TheShaderManager->Effects.Bodycam;
	// (Also the microphone, every frame: on while Bodycam is, off at once when it is switched off; installed on first use.)
	BodycamAudio::Settings mic = MicSettings;
	if (!cam || !cam->Enabled) mic.Mix = 0.0f;
	BodycamAudio::Wanted = mic;
	if (mic.Mix > 0.0f) BodycamAudio::Install();
	if (!Player || !WorldSceneGraph || TheSettingManager->SettingsMain.CameraMode.Enabled) return;
	const float wide = cam && cam->Enabled ? cam->WideView : 0.0f;
	const bool free = !Player->IsAiming() && InterfaceManager->IsActive(Menu::MenuType::kMenuType_None) && !Player->IsVanity();
	const float dt = (float)std::clamp((double)TheFrameRateManager->ElapsedTime, 0.0, 0.1);
	auto set = [](float fov) {
		Player->worldFoV = fov;
		if (fabsf(WorldSceneGraph->cameraFOV - fov) > 0.01f) WorldSceneGraph->UpdateParticleShaderFoV(fov);
	};
	if (wide > 0.0f) {
		// UNOFFICIAL 2026-11-02 (hidden-state review): the FOV to go back to is taken only while the view is free. Taken while aiming
		// (the game's zoomed FOV) it stuck after Bodycam was switched off. [Shaders.Bodycam.Main] FreeViewRestore false = as before.
		if (!widened && (free || !TheSettingManager->GetSettingI("Shaders.Bodycam.Main", "FreeViewRestore"))) { before = current = Player->worldFoV; widened = true; }
		if (!widened) return;	// switched on while aiming / in a menu: start once the view is free
		if (!free) { current = Player->worldFoV; return; }
		current = fabsf(wide - current) < 0.05f ? wide : current + (wide - current) * (std::min)(1.0f, dt * 6.0f);
		set(current);
	}
	else if (widened && free) {
		widened = false;
		set(before);
	}
}

bool BodycamEffect::ShouldHideDefaultHud(bool abPipboyVisible) {
	BodycamEffect* cam = TheShaderManager ? TheShaderManager->Effects.Bodycam : nullptr;
	if (!cam || !cam->Enabled || !cam->MinimalHud) return false;
	if (!Player || !Player->parentCell || !InterfaceManager) return false;
	if (abPipboyVisible || InterfaceManager->pipBoyMode != 0) return false;
	if (InterfaceManager->currentMode != 1 || InterfaceManager->menuStack[0] != Menu::kMenuType_None) return false;
	const auto& gs = TheShaderManager->GameState;
	if (gs.VATSIsOn || gs.PipBoyActive || gs.isDialog || gs.isPersuasion || gs.FaceMenuIsOn) return false;
	return true;
}

void BodycamEffect::DrawMinimalHud() {
	if (!ShouldHideDefaultHud(false) || !ImGui::GetCurrentContext()) return;
	BodycamEffect* cam = TheShaderManager->Effects.Bodycam;
	const ImGuiIO& io = ImGui::GetIO();
	const ImVec2 disp = io.DisplaySize;
	if (disp.x < 100.0f || disp.y < 100.0f) return;
	const float dt = std::clamp(io.DeltaTime > 0.0f ? io.DeltaTime : 0.016f, 0.001f, 0.1f);
	const float sc = std::clamp(disp.y / 1080.0f, 0.5f, 3.0f);
	const float baseOpacity = cam->MinimalHudOpacity;
	const bool autoFade = cam->MinimalHudAutoFade;

	// Player stats (cast signed so negative temporary debuffs never underflow unsigned).
	float hpFrac = 1.0f;
	float apFrac = 1.0f;
	if (Player->IsAlive()) {
		const SInt32 baseHp = (SInt32)Player->GetBaseActorValue(Actor::ActorVal::kActorVal_Health);
		if (baseHp > 0) {
			const SInt32 curHp = (std::max)((SInt32)0, (SInt32)Player->GetActorValue(Actor::ActorVal::kActorVal_Health));
			hpFrac = std::clamp((float)curHp / (float)baseHp, 0.0f, 1.0f);
		}
		const SInt32 baseAp = (SInt32)Player->GetBaseActorValue(Actor::ActorVal::kActorVal_ActionPoints);
		if (baseAp > 0) {
			const SInt32 curAp = (std::max)((SInt32)0, (SInt32)Player->GetActorValue(Actor::ActorVal::kActorVal_ActionPoints));
			apFrac = std::clamp((float)curAp / (float)baseAp, 0.0f, 1.0f);
		}
	}

	const bool weaponOut = Player->process && Player->process->IsWeaponOut();
	const bool aiming = Player->IsAiming();
	InventoryChanges::EntryData* ammo = Player->process ? ((MiddleHighProcess*)Player->process)->ammoInfo : nullptr;
	const bool hasAmmo = weaponOut && ammo && ammo->type && ammo->countDelta >= 0;
	const int ammoCount = hasAmmo ? ammo->countDelta : -1;

	float heading = fmodf(D3DXToDegree(Player->rot.z), 360.0f);
	if (heading < 0.0f) heading += 360.0f;

	// Contextual auto-fade state.
	static float hpFade = 0.5f, apFade = 0.0f, ammoFade = 0.0f, compassFade = 0.55f;
	static float lastHeading = 0.0f, ammoPulse = 0.0f, lowHpPhase = 0.0f;
	static int lastAmmo = -1;
	static bool havePrevHeading = false;

	float dHeading = 0.0f;
	if (havePrevHeading) {
		dHeading = fmodf(heading - lastHeading + 540.0f, 360.0f) - 180.0f;
	}
	lastHeading = heading;
	havePrevHeading = true;

	if (hasAmmo && ammoCount != lastAmmo) {
		ammoPulse = 1.5f;
		lastAmmo = ammoCount;
	}
	else if (!hasAmmo) {
		lastAmmo = -1;
		ammoPulse = 0.0f;
	}
	else {
		ammoPulse = (std::max)(0.0f, ammoPulse - dt);
	}
	lowHpPhase = fmodf(lowHpPhase + dt * 3.8f, 6.2831853f);

	float hpTarget = 1.0f, apTarget = 0.85f, ammoTarget = hasAmmo ? 1.0f : 0.0f, compassTarget = 0.85f;
	if (autoFade) {
		hpTarget = hpFrac >= 0.98f ? 0.35f : 1.0f;
		if (hpFrac < 0.30f) hpTarget = 0.72f + 0.28f * (0.5f + 0.5f * sinf(lowHpPhase));
		apTarget = apFrac >= 0.99f ? 0.0f : 0.85f;
		ammoTarget = !hasAmmo ? 0.0f : (ammoPulse > 0.0f ? 1.0f : 0.55f);
		compassTarget = fabsf(dHeading) > 0.3f ? 0.95f : 0.55f;
	}

	auto ease = [dt](float& v, float target, float tau) {
		v += (target - v) * (1.0f - expf(-dt / tau));
	};
	ease(hpFade, hpTarget, 0.28f);
	ease(apFade, apTarget, 0.20f);
	ease(ammoFade, ammoTarget, 0.22f);
	ease(compassFade, compassTarget, 0.30f);

	ImDrawList* draw = ImGui::GetBackgroundDrawList();
	ImFont* font = ImGui::GetFont();
	const float fontSize = 13.0f * sc;

	auto colWithAlpha = [](int r, int g, int b, float a) -> ImU32 {
		return IM_COL32(r, g, b, (int)std::clamp(a * 255.0f, 0.0f, 255.0f));
	};

	// 1. Bottom-left: ultra-thin HP & AP hairlines.
	const float hpAlpha = baseOpacity * hpFade;
	if (hpAlpha > 0.01f) {
		const float barX = 34.0f * sc;
		const float barY = disp.y - 34.0f * sc;
		const float hpW = 112.0f * sc;
		const float hpH = (std::max)(1.5f, 2.0f * sc);
		draw->AddRectFilled(ImVec2(barX, barY), ImVec2(barX + hpW, barY + hpH), colWithAlpha(235, 235, 228, hpAlpha * 0.18f));
		int r = 235, g = 235, b = 228;
		if (hpFrac < 0.30f) { r = 215; g = 78; b = 72; }
		else if (hpFrac < 0.55f) { r = 232; g = 185; b = 115; }
		if (hpFrac > 0.005f) {
			draw->AddRectFilled(ImVec2(barX, barY), ImVec2(barX + hpW * hpFrac, barY + hpH), colWithAlpha(r, g, b, hpAlpha));
		}

		const float apAlpha = baseOpacity * apFade;
		if (apAlpha > 0.01f) {
			const float apY = barY + hpH + 5.0f * sc;
			const float apW = 82.0f * sc;
			const float apH = (std::max)(1.0f, 1.5f * sc);
			draw->AddRectFilled(ImVec2(barX, apY), ImVec2(barX + apW, apY + apH), colWithAlpha(190, 212, 224, apAlpha * 0.18f));
			if (apFrac > 0.005f) {
				draw->AddRectFilled(ImVec2(barX, apY), ImVec2(barX + apW * apFrac, apY + apH), colWithAlpha(190, 212, 224, apAlpha));
			}
		}
	}

	// 2. Bottom-right: crisp bare ammo integer.
	const float ammoAlpha = baseOpacity * ammoFade;
	if (hasAmmo && ammoAlpha > 0.01f) {
		char buf[24];
		std::snprintf(buf, sizeof(buf), "%d", ammoCount);
		const ImVec2 sz = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, buf);
		const ImVec2 pos(disp.x - 36.0f * sc - sz.x, disp.y - 34.0f * sc - sz.y);
		draw->AddText(font, fontSize, ImVec2(pos.x + 1.0f * sc, pos.y + 1.0f * sc), colWithAlpha(0, 0, 0, ammoAlpha * 0.45f), buf);
		draw->AddText(font, fontSize, pos, colWithAlpha(235, 235, 228, ammoAlpha), buf);
	}

	// 3. Top-center: whisper-faint cardinal + 3-digit bearing + hairline tick.
	const float compAlpha = baseOpacity * compassFade;
	if (compAlpha > 0.01f) {
		static const char* kCardinals[8] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
		const int idx = ((int)floorf((heading + 22.5f) / 45.0f)) & 7;
		const int degInt = ((int)floorf(heading + 0.5f)) % 360;
		char buf[24];
		std::snprintf(buf, sizeof(buf), "%s  %03d", kCardinals[idx], degInt);
		const float smallFont = 11.5f * sc;
		const ImVec2 sz = font->CalcTextSizeA(smallFont, FLT_MAX, 0.0f, buf);
		const float cx = disp.x * 0.5f;
		const ImVec2 pos(cx - sz.x * 0.5f, 18.0f * sc);
		draw->AddText(font, smallFont, ImVec2(pos.x + 1.0f * sc, pos.y + 1.0f * sc), colWithAlpha(0, 0, 0, compAlpha * 0.40f), buf);
		draw->AddText(font, smallFont, pos, colWithAlpha(235, 235, 228, compAlpha), buf);
		const float tickY = pos.y + sz.y + 3.0f * sc;
		draw->AddRectFilled(ImVec2(cx - 12.0f * sc, tickY), ImVec2(cx + 12.0f * sc, tickY + (std::max)(1.0f, sc)), colWithAlpha(235, 235, 228, compAlpha * 0.45f));
	}

	// 4. Center: whisper-faint interact pinprick dot when not aiming down sights.
	if (!aiming && baseOpacity > 0.01f) {
		const ImVec2 center(disp.x * 0.5f, disp.y * 0.5f);
		const float dotAlpha = baseOpacity * 0.55f;
		draw->AddCircleFilled(center, 2.2f * sc, colWithAlpha(0, 0, 0, dotAlpha * 0.28f), 12);
		draw->AddCircleFilled(center, 1.3f * sc, colWithAlpha(235, 235, 228, dotAlpha), 12);
	}
}
