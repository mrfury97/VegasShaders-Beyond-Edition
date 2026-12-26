#pragma once
// UNOFFICIAL 2026-12-16: NVIDIA Reflex 2 Frame Warp ([Shaders.TAA.FrameWarp]) controller for Fallout: New Vegas.
// Protocol 5 (2026-12-18): late hardware mouse deltas come from NvrDlssHelper.exe's separate-process RIDEV_INPUTSINK thread
// (shared-memory atomics via Upscaler::ReadLatewarpRawMouse), so FalloutNV.exe NEVER calls RegisterRawInputDevices and never
// interferes with DirectInput8 (dinput8.dll DIEmWin) or NVSE mouse mods. Auto-calibrates rad/count against InvViewMatrix camera
// turns, guards against menus/Pip-Boy/VATS/dialogue/cutscenes/camera locks, and submits NGX feature 15 right before HUD draw.

#include "FrameWarpMath.h"
#include "Upscaler.h"
#include "ImGuiManager.h"
#include "RenderRect.h"
#include "DeferredFirstPerson.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace FrameWarp {

	namespace detail {
		// Lock-free atomics shared between DirectInput8 mouse poll hook and render thread (zero Win32 Raw Input in FalloutNV.exe).
		inline std::atomic<bool> sEnabled{ false };
		inline std::atomic<bool> sBaseValid{ false };
		inline std::atomic<int64_t> sBaseRawX{ 0 };
		inline std::atomic<int64_t> sBaseRawY{ 0 };
		inline std::atomic<int64_t> sConsumedDX{ 0 };
		inline std::atomic<int64_t> sConsumedDY{ 0 };

		inline FrameWarpMath::MouseCalibrator sCalib;
		inline bool sHasPrevCam = false;
		inline float sPrevRight[3] = { 1.0f, 0.0f, 0.0f };
		inline float sPrevUp[3]    = { 0.0f, 0.0f, 1.0f };
		inline float sPrevFwd[3]   = { 0.0f, 1.0f, 0.0f };
		inline UInt64 sWarpedFrames = 0;
		inline UInt64 sSkippedZeroFrames = 0;
		inline UInt64 sLastLogFrame = 0;

		inline void ClearAccumulators() {
			sBaseValid.store(false, std::memory_order_relaxed);
			sBaseRawX.store(0, std::memory_order_relaxed);
			sBaseRawY.store(0, std::memory_order_relaxed);
			sConsumedDX.store(0, std::memory_order_relaxed);
			sConsumedDY.store(0, std::memory_order_relaxed);
		}
	} // namespace detail

	// Called from ImGuiManager's DirectInput8 GetDeviceState hook when the game (not ImGui) receives mouse counts.
	// Instant no-op when FrameWarp is disabled so stale counts never accumulate across the session.
	inline void OnGameMousePoll(LONG diDX, LONG diDY) {
		if (!detail::sEnabled.load(std::memory_order_relaxed)) return;
		int64_t rawX = 0, rawY = 0;
		if (Upscaler::ReadLatewarpRawMouse(rawX, rawY)) {
			detail::sBaseRawX.store(rawX, std::memory_order_relaxed);
			detail::sBaseRawY.store(rawY, std::memory_order_relaxed);
			detail::sBaseValid.store(true, std::memory_order_relaxed);
		} else {
			detail::sBaseValid.store(false, std::memory_order_relaxed);
		}
		if (diDX) detail::sConsumedDX.fetch_add(diDX, std::memory_order_relaxed);
		if (diDY) detail::sConsumedDY.fetch_add(diDY, std::memory_order_relaxed);
	}

	inline void Shutdown() {
		detail::sEnabled.store(false, std::memory_order_relaxed);
		detail::ClearAccumulators();
		detail::sCalib.Reset();
		detail::sHasPrevCam = false;
	}

	// Called right after post-tonemap EffectChain ends (hudless world picture in RenderTarget, before HUD drawing).
	inline void Render(IDirect3DDevice9* Device, IDirect3DSurface9* RenderTarget) {
		if (!Device || !RenderTarget || !TheSettingManager || !TheRenderManager || !TheShaderManager) return;

		static const char* const kSec = "Shaders.TAA.FrameWarp";
		const bool enabled = TheSettingManager->GetSettingI(kSec, "Enabled") != 0;
		Upscaler::SetLatewarpWanted(enabled);
		if (!enabled) {
			if (detail::sEnabled.exchange(false, std::memory_order_relaxed)) {
				detail::ClearAccumulators();
			}
			detail::sCalib.OnCutOrMenu();
			detail::sHasPrevCam = false;
			return;
		}
		if (!detail::sEnabled.load(std::memory_order_relaxed)) {
			detail::ClearAccumulators();
			detail::sEnabled.store(true, std::memory_order_relaxed);
		}
		const bool maskFirstPerson = TheSettingManager->GetSettingI(kSec, "MaskFirstPerson") != 0;
		const float maxAngleDeg = std::clamp(TheSettingManager->GetSettingF(kSec, "MaxAngleDeg"), 1.0f, 15.0f);
		const float debugForceYawDeg = std::clamp(TheSettingManager->GetSettingF(kSec, "DebugForceYawDeg"), -10.0f, 10.0f);

		ImGuiManager::EnsureMouseHook();

		const int64_t consumedDX = detail::sConsumedDX.exchange(0, std::memory_order_relaxed);
		const int64_t consumedDY = detail::sConsumedDY.exchange(0, std::memory_order_relaxed);
		int64_t lateDX = 0, lateDY = 0;
		int64_t curRawX = 0, curRawY = 0;
		if (detail::sBaseValid.load(std::memory_order_relaxed) && Upscaler::ReadLatewarpRawMouse(curRawX, curRawY)) {
			lateDX = curRawX - detail::sBaseRawX.load(std::memory_order_relaxed);
			lateDY = curRawY - detail::sBaseRawY.load(std::memory_order_relaxed);
		}

		const auto& gs = TheShaderManager->GameState;
		auto* const ui = InterfaceManager;
		const bool inMenuOrCut =
			!Player || !Player->parentCell ||
			!ui || ui->currentMode != 1 || ui->IsActive(Menu::kMenuType_Loading) ||
			gs.PipBoyActive || gs.VATSIsOn || gs.OverlayIsOn || gs.isDialog || gs.isPersuasion || gs.FaceMenuIsOn || gs.isCameraCut ||
			ImGuiManager::IsVisible();

		// Extract current camera axes (InvViewMatrix rows: row0=Right, row1=Up, row2=Forward in Gamebryo Z-up world).
		const D3DXMATRIX& invV = TheRenderManager->InvViewMatrix;
		const float curRight[3] = { invV._11, invV._12, invV._13 };
		const float curUp[3]    = { invV._21, invV._22, invV._23 };
		const float curFwd[3]   = { invV._31, invV._32, invV._33 };

		if (detail::sHasPrevCam) {
			float actualDYaw = 0.0f, actualDPitch = 0.0f;
			FrameWarpMath::MeasureCameraTurn(detail::sPrevRight, detail::sPrevUp, detail::sPrevFwd, curFwd, actualDYaw, actualDPitch);
			const bool atPitchClamp = std::fabs(curFwd[2]) > 0.96f;
			detail::sCalib.Observe(consumedDX, consumedDY, actualDYaw, actualDPitch, !inMenuOrCut, atPitchClamp);
		}
		std::memcpy(detail::sPrevRight, curRight, sizeof(curRight));
		std::memcpy(detail::sPrevUp,    curUp,    sizeof(curUp));
		std::memcpy(detail::sPrevFwd,   curFwd,   sizeof(curFwd));
		detail::sHasPrevCam = true;

		if (inMenuOrCut) return;

		// Pre-warm standalone Latewarp helper during idle frames so first mouse movement has zero startup hitch.
		const bool dlssWanted = TheSettingManager->GetSettingI("Shaders.TAA.Status", "Enabled") != 0 &&
			TheSettingManager->GetSettingI("Shaders.TAA.DLSS", "Enabled") != 0;
		Upscaler::WarmupLatewarp(RenderTarget, dlssWanted);

		float dYaw = 0.0f, dPitch = 0.0f;
		constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
		if (std::fabs(debugForceYawDeg) >= 0.01f) {
			dYaw = debugForceYawDeg * kDegToRad;
			dPitch = 0.0f;
		} else {
			if (!detail::sCalib.PredictTurn(lateDX, lateDY, dYaw, dPitch)) {
				detail::sSkippedZeroFrames++;
				return;
			}
		}

		const D3DXMATRIX& P = TheRenderManager->projMatrix;
		float M[16] = {}, invM[16] = {};
		if (!FrameWarpMath::BuildWarpMatrices(
			P._11, P._22,
			curRight[2], curUp[2], curFwd[2],
			dYaw, dPitch, maxAngleDeg * kDegToRad,
			M, invM)) {
			return;
		}

		// Determine active viewmodel depth subrect size (handles RenderScale < 1 and FirstPersonNativeScale seamlessly).
		const bool isFp = TheCameraManager && TheCameraManager->IsFirstPerson();
		IDirect3DTexture9* vmDepth = (maskFirstPerson && isFp && TheTextureManager) ? TheTextureManager->DepthTextureViewModel : nullptr;
		UINT vmW = TheRenderManager->width;
		UINT vmH = TheRenderManager->height;
		if (vmDepth) {
			D3DSURFACE_DESC vmDesc = {};
			if (SUCCEEDED(vmDepth->GetLevelDesc(0, &vmDesc))) {
				vmW = vmDesc.Width;
				vmH = vmDesc.Height;
				// If RenderScale < 1 drew the viewmodel into the top-left RenderRect (and FirstPersonNativeScale did not draw native-res),
				// RenderRect::End() has already run by PostTonemap, so read LastScaleX/Y when LastRectFrame matches this frame.
				const bool usedRenderRect = TheFrameRateManager && RenderRect::LastRectFrame == TheFrameRateManager->FrameNumber &&
					RenderRect::LastScaleX < 0.999f && RenderRect::LastScaleY < 0.999f;
				if (usedRenderRect && !DeferredFirstPerson::NativeLayerActive &&
					vmW == TheRenderManager->width && vmH == TheRenderManager->height) {
					vmW = (UINT)std::floor((float)vmW * RenderRect::LastScaleX + 0.5f);
					vmH = (UINT)std::floor((float)vmH * RenderRect::LastScaleY + 0.5f);
				}
			}
		}

		if (Upscaler::EvaluateLatewarp(
			Device, RenderTarget, vmDepth, vmW, vmH,
			TheRenderManager->IsReversedDepth(), maskFirstPerson && isFp,
			M, invM)) {
			detail::sWarpedFrames++;
			const UInt64 fn = TheFrameRateManager ? TheFrameRateManager->FrameNumber : detail::sWarpedFrames;
			if (detail::sWarpedFrames == 1 || (fn - detail::sLastLogFrame >= 1800 && detail::sWarpedFrames > 1)) {
				detail::sLastLogFrame = fn;
				Logger::Log("UNOFFICIAL FrameWarp: %llu warped / %llu idle frames (calib=%.5f/%.5f rad/cnt, last turn=%.2f/%.2f deg, mask=%s)",
					(unsigned long long)detail::sWarpedFrames, (unsigned long long)detail::sSkippedZeroFrames,
					detail::sCalib.radPerCountX, detail::sCalib.radPerCountY,
					dYaw / kDegToRad, dPitch / kDegToRad, (vmDepth != nullptr) ? "1st-person" : "off");
			}
		}
	}

} // namespace FrameWarp
