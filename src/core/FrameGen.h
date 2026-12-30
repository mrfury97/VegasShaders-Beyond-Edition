#pragma once
// UNOFFICIAL 2026-12-26: NVIDIA DLSS 4 Frame Generation / Multi-Frame Generation ([Shaders.TAA.FrameGen]) controller
// for Fallout: New Vegas via the 64-bit out-of-process NvrDlssHelper.exe (Protocol 6, nvngx_dlssg.dll).
//
// How a frame flows:
//   1. PostTonemap (ShaderManager.cpp, right after FrameWarp): captures the pre-HUD HUDLess color + camera matrices
//      into the helper's shared fgHudless image so DLSS-G can separate & preserve crisp HUD elements.
//   2. PresentHook (Render.cpp, outside BeginScene/EndScene): captures the final post-HUD Backbuffer, invokes DLSS-G
//      in NvrDlssHelper.exe to synthesize 1..3 AI-interpolated intermediate frames (2x / 3x / 4x), immediately presents
//      the first interpolated frame, saves the real Backbuffer (and any extra MFG frames) into a small queue, and
//      returns immediately to FNV with zero main-thread stall.
//   3. OnRenderBegin (Render.cpp, start of RenderHook right after Main::Update, outside BeginScene): emits the queued
//      frame(s) (the saved real frame for 2x, or remaining MFG frames + real frame for 3x/4x) right at the mid-frame
//      boundary, with optional micro-pacing toward exact fractional intervals.

#include <algorithm>
#include <cmath>
#include <cstring>
#include "Upscaler.h"
#include "ImGuiManager.h"
#include "ReShadeIntegration.h"
#include "NvrVkSwapProxy.h"

namespace FrameGen {

	typedef HRESULT(__stdcall* PresentFn)(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);

	namespace detail {
		struct SavedSurf {
			IDirect3DTexture9* tex = nullptr;
			IDirect3DSurface9* surf = nullptr;
		};
		struct PendingItem {
			IDirect3DSurface9* surf = nullptr;	// points into sSavedReal or sSavedExtra[0..1]
			int64_t dueQpc = 0;
			bool hasRects = false;
			RECT srcRect = {};
			RECT dstRect = {};
			HWND hwnd = nullptr;
		};

		static const char* const kSec = "Shaders.TAA.FrameGen";
		inline bool sEnabled = false;
		inline UInt32 sBackend = 0;			// 0 = Auto (DLSS-G -> FSR 3.1.4), 1 = DLSS-G, 2 = FSR 3.1.4
		inline int sMultiplier = 2;
		inline bool sCaptureReShade = true;
		inline bool sUseHudless = true;
		inline int sPacing = 0;
		inline bool sSkipInMenus = true;
		inline bool sOverlayPresenter = true;
		inline UInt32 sPresentMode = 2;
		inline HWND sGameHwnd = nullptr;
		inline HWND sHostOverlayHwnd = nullptr;
		inline bool sHostOverlayClassReg = false;
		inline bool sDlssOffLogged = false;

		inline UINT sWidth = 0;
		inline UINT sHeight = 0;
		inline D3DFORMAT sFmt = D3DFMT_UNKNOWN;
		inline SavedSurf sIncomingReal;		// captures new frame N+1 BEFORE draining any leftover N frames onto bb!
		inline SavedSurf sSavedReal;		// holds real frame N until emitted
		inline SavedSurf sSavedExtra[2];	// extra MFG outputs (interp[1], interp[2]) for 3x / 4x

		inline PendingItem sQueue[4] = {};
		inline int sQueueHead = 0;
		inline int sQueueCount = 0;
		inline bool sInSyntheticPresent = false;

		inline bool sHasPostTonemap = false;
		inline UInt64 sPostTonemapFrame = 0;
		inline bool sInMenuOrCut = true;
		inline bool sNeedsHistoryPrime = true;
		inline UInt64 sBackbufferFrameId = 0;

		inline bool sHasPrevVP = false;
		inline D3DXMATRIX sPrevViewProj;
		inline float sPrevCamPos[3] = {};
		inline Upscaler::FrameGenInputs sFrameIn;

		// UNOFFICIAL 2026-12-26: Post-ReShade Vulkan capture handoff (PresentHook -> next OnRenderBegin)
		inline bool sPendingPostReShade = false;
		inline uint32_t sPendingPostPrevPresent = 0;
		inline uint32_t sPendingPostPrevCapture = 0;
		inline Upscaler::FrameGenInputs sPendingPostIn;
		inline bool sPostReShadeActive = false;

		inline int64_t sQpcFreq = 0;
		inline int64_t sLastRealPresentQpc = 0;
		inline double sAvgRealFrameMs = 16.67;

		inline UInt64 sRealFrames = 0;
		inline UInt64 sGenFrames = 0;
		inline UInt64 sPresentedTotal = 0;
		inline UInt64 sDlssgDisabledFrames = 0;
		inline UInt64 sLastLogFrame = 0;
		inline int64_t sLogWindowStartQpc = 0;
		inline UInt64 sLogWindowReal = 0;
		inline UInt64 sLogWindowPresented = 0;

		inline int64_t NowQpc() {
			if (!sQpcFreq) {
				LARGE_INTEGER f = {};
				QueryPerformanceFrequency(&f);
				sQpcFreq = f.QuadPart ? f.QuadPart : 1;
			}
			LARGE_INTEGER t = {};
			QueryPerformanceCounter(&t);
			return t.QuadPart;
		}

		inline double QpcToMs(int64_t delta) {
			return sQpcFreq ? ((double)delta * 1000.0 / (double)sQpcFreq) : 0.0;
		}

		inline int64_t MsToQpc(double ms) {
			return sQpcFreq ? (int64_t)(ms * (double)sQpcFreq / 1000.0) : 0;
		}

		inline void ReleaseSurf(SavedSurf& s) {
			if (s.surf) { s.surf->Release(); s.surf = nullptr; }
			if (s.tex) { s.tex->Release(); s.tex = nullptr; }
		}

		inline LRESULT CALLBACK HostOverlayWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
			if (msg == WM_ERASEBKGND) return 1;
			if (msg == WM_SETCURSOR) { SetCursor(nullptr); return TRUE; }
			if (msg == WM_NCHITTEST) return HTTRANSPARENT;
			if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
			return DefWindowProcW(hwnd, msg, wp, lp);
		}

		inline HWND EnsureHostOverlayHwnd() {
			if (sHostOverlayHwnd && IsWindow(sHostOverlayHwnd)) return sHostOverlayHwnd;
			if (!sGameHwnd || !IsWindow(sGameHwnd)) return nullptr;
			RECT cr = {};
			POINT pt = { 0, 0 };
			if (!GetClientRect(sGameHwnd, &cr) || !ClientToScreen(sGameHwnd, &pt)) return nullptr;
			const int cw = cr.right - cr.left;
			const int ch = cr.bottom - cr.top;
			if (cw < 64 || ch < 64) return nullptr;

			HINSTANCE inst = GetModuleHandleW(nullptr);
			if (!sHostOverlayClassReg) {
				WNDCLASSEXW wc = { sizeof(wc) };
				wc.style = CS_HREDRAW | CS_VREDRAW;
				wc.lpfnWndProc = HostOverlayWndProc;
				wc.hInstance = inst;
				wc.lpszClassName = L"NvrFgHostOverlayWnd";
				RegisterClassExW(&wc);
				sHostOverlayClassReg = true;
			}
			// UNOFFICIAL 2026-12-26: Foreground-PID HWND owned by FalloutNV.exe (0 MB D3D11 VA inside 32-bit FNV!).
			// 64-bit NvrDlssHelper.exe binds its DXGI FLIP_DISCARD | ALLOW_TEARING swapchain directly to this HWND so
			// PID(swapchain HWND) == PID(GetForegroundWindow()), engaging hardware G-SYNC on Windows 11!
			sHostOverlayHwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE, L"NvrFgHostOverlayWnd", L"",
				WS_POPUP | WS_CLIPSIBLINGS, pt.x, pt.y, cw, ch, nullptr, nullptr, inst, nullptr);
			ReShadeIntegration::SetHostOverlayHwnd(sHostOverlayHwnd);
			return sHostOverlayHwnd;
		}

		inline void DestroyHostOverlayHwnd() {
			ReShadeIntegration::SetHostOverlayHwnd(nullptr);
			if (sHostOverlayHwnd) {
				if (IsWindow(sHostOverlayHwnd)) {
					ShowWindow(sHostOverlayHwnd, SW_HIDE);
					DestroyWindow(sHostOverlayHwnd);
				}
				sHostOverlayHwnd = nullptr;
			}
		}

		inline void SyncOverlayState(bool active, bool overlayMode, UInt32 packedPm) {
			// Single-swapchain Vulkan ICD proxy needs zero overlay HWND; when falling back to the 64-bit DXGI overlay
			// (e.g., live-toggled FG or FSR+FG without ICD hook), provide a FalloutNV.exe-owned HWND for Win11 G-SYNC.
			const bool wantHost = !NvrVkSwapProxy::IsActive() && active && overlayMode;
			HWND hostHwnd = wantHost ? EnsureHostOverlayHwnd() : nullptr;
			if (!wantHost && sHostOverlayHwnd && IsWindow(sHostOverlayHwnd) && IsWindowVisible(sHostOverlayHwnd)) {
				ShowWindow(sHostOverlayHwnd, SW_HIDE);
			}
			Upscaler::SetFrameGenOverlayState(sGameHwnd, active, overlayMode, packedPm, hostHwnd);
		}

		inline void ReleaseResources() {
			ReleaseSurf(sIncomingReal);
			ReleaseSurf(sSavedReal);
			ReleaseSurf(sSavedExtra[0]);
			ReleaseSurf(sSavedExtra[1]);
			sWidth = sHeight = 0;
			sFmt = D3DFMT_UNKNOWN;
			sQueueHead = sQueueCount = 0;
		}

		inline bool EnsureSurfaces(IDirect3DDevice9* dev, UINT w, UINT h, D3DFORMAT fmt) {
			if (sSavedReal.surf && sIncomingReal.surf && sWidth == w && sHeight == h && sFmt == fmt) return true;
			ReleaseResources();
			auto makeOne = [&](SavedSurf& dst) -> bool {
				if (FAILED(dev->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, fmt, D3DPOOL_DEFAULT, &dst.tex, nullptr)) || !dst.tex)
					return false;
				if (FAILED(dst.tex->GetSurfaceLevel(0, &dst.surf)) || !dst.surf) {
					ReleaseSurf(dst);
					return false;
				}
				return true;
			};
			if (!makeOne(sIncomingReal) || !makeOne(sSavedReal) || !makeOne(sSavedExtra[0]) || !makeOne(sSavedExtra[1])) {
				ReleaseResources();
				return false;
			}
			sWidth = w;
			sHeight = h;
			sFmt = fmt;
			return true;
		}

		inline bool CopySurface(IDirect3DDevice9* dev, IDirect3DSurface9* src, IDirect3DSurface9* dst) {
			if (!dev || !src || !dst) return false;
			HRESULT hr = dev->StretchRect(src, nullptr, dst, nullptr, D3DTEXF_NONE);
			if (FAILED(hr)) hr = dev->StretchRect(src, nullptr, dst, nullptr, D3DTEXF_POINT);
			return SUCCEEDED(hr);
		}

		inline void PaceUntil(int64_t dueQpc, double maxWaitMs) {
			if (maxWaitMs <= 0.0) return;
			const int64_t now = NowQpc();
			if (now >= dueQpc) return;
			double remMs = QpcToMs(dueQpc - now);
			if (remMs > maxWaitMs) dueQpc = now + MsToQpc(maxWaitMs);
			while (true) {
				const int64_t cur = NowQpc();
				if (cur >= dueQpc) break;
				const double left = QpcToMs(dueQpc - cur);
				if (left > 1.5) Sleep(1);
				else Sleep(0);
			}
		}

		inline bool EmitQueuedOne(IDirect3DDevice9* dev, PresentFn origPresent, bool allowPace, double maxWaitMs) {
			if (sQueueCount <= 0 || !dev || !origPresent) return false;
			const PendingItem item = sQueue[sQueueHead];
			sQueueHead = (sQueueHead + 1) & 3;
			sQueueCount--;

			if (allowPace && item.dueQpc > 0) {
				PaceUntil(item.dueQpc, maxWaitMs);
			}

			IDirect3DSurface9* bb = nullptr;
			if (SUCCEEDED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) {
				if (CopySurface(dev, item.surf, bb)) {
					sInSyntheticPresent = true;
					origPresent(dev, item.hasRects ? &item.srcRect : nullptr,
						item.hasRects ? &item.dstRect : nullptr, item.hwnd, nullptr);
					sInSyntheticPresent = false;
					sPresentedTotal++;
					sLogWindowPresented++;
				}
				bb->Release();
				return true;
			}
			return false;
		}

		inline void DrainAllQueued(IDirect3DDevice9* dev, PresentFn origPresent, bool allowPace, double maxWaitMs) {
			while (sQueueCount > 0) {
				EmitQueuedOne(dev, origPresent, allowPace, maxWaitMs);
			}
		}

		inline UInt32 PackedPresentMode() {
			return (sPresentMode & 0xFFu) | (((UInt32)sPacing & 0xFFu) << 8);
		}

		inline void RefreshSettings() {
			if (!TheSettingManager) return;
			const bool en = TheSettingManager->GetSettingI(kSec, "Enabled") != 0;
			sBackend = (UInt32)std::clamp(TheSettingManager->GetSettingI(kSec, "Backend"), 0, 2);
			sMultiplier = std::clamp(TheSettingManager->GetSettingI(kSec, "Multiplier"), 2, 4);
			sCaptureReShade = TheSettingManager->GetSettingI(kSec, "CaptureReShade") != 0;
			sUseHudless = TheSettingManager->GetSettingI(kSec, "UseHudless") != 0;
			sPacing = std::clamp(TheSettingManager->GetSettingI(kSec, "Pacing"), 0, 2);
			sSkipInMenus = TheSettingManager->GetSettingI(kSec, "SkipInMenus") != 0;
			sOverlayPresenter = TheSettingManager->GetSettingI(kSec, "OverlayPresenter") != 0;
			sPresentMode = (UInt32)std::clamp(TheSettingManager->GetSettingI(kSec, "PresentMode"), 0, 2);

			const bool upscalerEnabled = TheSettingManager->GetSettingI("Shaders.TAA.Status", "Enabled") != 0 &&
				(TheSettingManager->GetSettingI("Shaders.TAA.DLSS", "Enabled") != 0 ||
				 TheSettingManager->GetSettingI("Shaders.TAA.FSR", "Enabled") != 0);
			if (en && !upscalerEnabled) {
				if (!sDlssOffLogged) {
					sDlssOffLogged = true;
					Logger::Log("UNOFFICIAL FrameGen: [Shaders.TAA.FrameGen] Enabled=true requires [Shaders.TAA.DLSS] or [Shaders.TAA.FSR] Enabled=true (and TAA Enabled=true) for depth & motion vectors; staying inactive.");
				}
				Upscaler::SetFrameGenWanted(false);
				sEnabled = false;
				return;
			}
			if (!en) sDlssOffLogged = false;
			sEnabled = en;
			Upscaler::SetFrameGenWanted(en);
		}
	} // namespace detail

	inline bool IsEnabled() {
		if (!TheSettingManager) return false;
		return TheSettingManager->GetSettingI(detail::kSec, "Enabled") != 0;
	}

	inline bool IsSyntheticPresent() {
		return detail::sInSyntheticPresent;
	}

	// Called at the start of RenderHook (after Main::Update, outside BeginScene/EndScene).
	inline void OnRenderBegin(IDirect3DDevice9* dev, PresentFn origPresent) {
		detail::RefreshSettings();
		if (!detail::sEnabled) {
			detail::sPendingPostReShade = false;
			detail::sPostReShadeActive = false;
			ReShadeIntegration::DisablePostReShadeCapture();
			detail::SyncOverlayState(false, false, 0);
			if (detail::sQueueCount > 0 && dev && origPresent) {
				detail::DrainAllQueued(dev, origPresent, false, 0.0);
			}
			detail::sNeedsHistoryPrime = true;
			detail::sHasPrevVP = false;
			return;
		}
		if (ReShadeIntegration::IsOverlayOpen()) {
			detail::sPendingPostReShade = false;
			detail::SyncOverlayState(false, detail::sOverlayPresenter, detail::PackedPresentMode());
			detail::sNeedsHistoryPrime = true;
			return;
		}
		if (detail::sOverlayPresenter) {
			// Overlay presenter runs on its own 64-bit thread; ensure legacy D3D9 queue stays empty.
			if (detail::sQueueCount > 0 && dev && origPresent) {
				detail::DrainAllQueued(dev, origPresent, false, 0.0);
			}
			return;
		}
		if (detail::sQueueCount > 0 && dev && origPresent) {
			// Emit the mid-frame queued frame(s) right between Main::Update and Main::Render.
			// Pacing=0: zero wait; Pacing=1: gentle micro-pace up to 3ms toward midpoint; Pacing=2: strict midpoint pace.
			const double maxWait = (detail::sPacing == 0) ? 0.0 : (detail::sPacing == 1 ? 3.0 : 12.0);
			if (detail::sQueueCount == 1) {
				detail::EmitQueuedOne(dev, origPresent, detail::sPacing > 0, maxWait);
			} else {
				// For 3x / 4x MFG, emit all intermediate queued frames that are due now and leave the final real frame
				// for just before next Present (or emit with pacing in strict mode).
				while (detail::sQueueCount > 1) {
					detail::EmitQueuedOne(dev, origPresent, detail::sPacing > 0, maxWait);
				}
				if (detail::sPacing == 2) {
					detail::EmitQueuedOne(dev, origPresent, true, maxWait);
				}
			}
		}
	}

	// Called at the end of ShaderManager::RenderEffects (post-tonemap, right after FrameWarp, BEFORE HUD).
	inline void OnPostTonemap(IDirect3DDevice9* dev, IDirect3DSurface9* renderTarget) {
		detail::RefreshSettings();
		if (!detail::sEnabled || !dev || !renderTarget || !TheRenderManager || !TheShaderManager) {
			detail::sHasPostTonemap = false;
			return;
		}
		const auto& gs = TheShaderManager->GameState;
		auto* const ui = InterfaceManager;
		const bool reshadeMenu = ReShadeIntegration::IsOverlayOpen();
		const bool inMenuOrCut =
			!Player || !Player->parentCell ||
			!ui || ui->currentMode != 1 || ui->IsActive(Menu::kMenuType_Loading) ||
			gs.PipBoyIsOn || gs.VATSIsOn || gs.OverlayIsOn || gs.isDialog || gs.isPersuasion || gs.FaceMenuIsOn || gs.isCameraCut ||
			ImGuiManager::IsVisible() || reshadeMenu;

		detail::sInMenuOrCut = (detail::sSkipInMenus && inMenuOrCut) || reshadeMenu || ImGuiManager::IsVisible();
		detail::sPostTonemapFrame = TheFrameRateManager ? TheFrameRateManager->FrameNumber : (detail::sPostTonemapFrame + 1);
		detail::sHasPostTonemap = true;

		if (detail::sInMenuOrCut) {
			detail::SyncOverlayState(false, detail::sOverlayPresenter, detail::PackedPresentMode());
			detail::sNeedsHistoryPrime = true;
			detail::sHasPrevVP = false;
			return;
		}

		// Snapshot camera matrices & axes for DLSS-G optical-flow guidance.
		const D3DXMATRIX& invV = TheRenderManager->InvViewMatrix;
		const float zNear = (TheRenderManager->CameraData.x > 0.0f) ? TheRenderManager->CameraData.x : 5.0f;
		const float zFar  = (TheRenderManager->CameraData.y > zNear) ? TheRenderManager->CameraData.y : 100000.0f;
		const float zStep = 1.0f / (zFar - zNear);
		// Build an unjittered, NON-REVERSED projection matrix matching NVR_DLSS_IMAGE_DEPTH (0 near .. 1 far).
		// TheRenderManager->projMatrix uses reversed depth (1 near .. 0 far) when IsReversedDepth() is true;
		// passing reversed-depth matrices with non-reversed depth (DepthInverted=false) inverted DLSS-G's
		// depth unprojection & clipToPrevClip reprojection and caused severe double-image warping during pans!
		D3DXMATRIX P = TheRenderManager->projMatrix;
		P._31 = 0.0f;
		P._32 = 0.0f;
		P._33 = zFar * zStep;
		P._34 = 1.0f;
		P._43 = -(zNear * zFar * zStep);
		P._44 = 0.0f;

		const float camPos[3]   = { invV._41, invV._42, invV._43 };
		const float camRight[3] = { invV._11, invV._12, invV._13 };
		const float camUp[3]    = { invV._21, invV._22, invV._23 };
		const float camFwd[3]   = { invV._31, invV._32, invV._33 };

		// Camera-relative view matrix (rotation only) so huge world positions keep full float32 precision in clip-to-prev-clip.
		D3DXMATRIX curViewRot = TheRenderManager->ViewMatrix;
		curViewRot._41 = curViewRot._42 = curViewRot._43 = 0.0f;
		D3DXMATRIX curVP = curViewRot * P;
		D3DXMATRIX invP, invCurVP;
		D3DXMatrixIdentity(&invP);
		D3DXMatrixIdentity(&invCurVP);
		D3DXMatrixInverse(&invP, nullptr, &P);
		D3DXMatrixInverse(&invCurVP, nullptr, &curVP);

		D3DXMATRIX clipToPrev, prevToClip;
		D3DXMatrixIdentity(&clipToPrev);
		D3DXMatrixIdentity(&prevToClip);
		if (detail::sHasPrevVP) {
			// Fold translation delta (curPos - prevPos) into previous camera-relative view.
			const float dx = camPos[0] - detail::sPrevCamPos[0];
			const float dy = camPos[1] - detail::sPrevCamPos[1];
			const float dz = camPos[2] - detail::sPrevCamPos[2];
			D3DXMATRIX deltaTrans;
			D3DXMatrixTranslation(&deltaTrans, dx, dy, dz);
			D3DXMATRIX prevVPRel = deltaTrans * detail::sPrevViewProj;
			clipToPrev = invCurVP * prevVPRel;
			D3DXMatrixInverse(&prevToClip, nullptr, &clipToPrev);
		}
		detail::sPrevViewProj = curVP;
		memcpy(detail::sPrevCamPos, camPos, sizeof(camPos));
		detail::sHasPrevVP = true;

		auto& in = detail::sFrameIn;
		in = Upscaler::FrameGenInputs{};
		in.MultiFrameCount = (UInt32)(detail::sMultiplier - 1);
		in.Backend = detail::sBackend;
		in.Reset = detail::sNeedsHistoryPrime || gs.isCameraCut;
		in.UseHudless = detail::sUseHudless;
		in.DepthInverted = false;	// NVR_DLSS_IMAGE_DEPTH is always 0 near .. 1 far (matches P above)
		in.ColorBuffersHdr = false;
		// UNOFFICIAL 2026-12-27: FrameGen.h already tracks FNV menus/VATS/Pip-Boy/pause/ImGui/ReShade overlay natively;
		// NVIDIA's heuristic menuDetection falsely triggered dis>0 suppressions during gameplay (micro-hitches on DLSS-G).
		in.MenuDetection = false;
		memcpy(in.CameraPos, camPos, sizeof(camPos));
		memcpy(in.CameraRight, camRight, sizeof(camRight));
		memcpy(in.CameraUp, camUp, sizeof(camUp));
		memcpy(in.CameraFwd, camFwd, sizeof(camFwd));
		in.CameraNear = zNear;
		in.CameraFar = zFar;
		in.CameraAspect = (TheRenderManager->height > 0) ? ((float)TheRenderManager->width / (float)TheRenderManager->height) : (16.0f / 9.0f);
		in.CameraFov = (P._22 > 1.0e-4f) ? (2.0f * std::atan(1.0f / P._22)) : 1.22173f;
		memcpy(in.CameraViewToClip, &P._11, 64);
		memcpy(in.ClipToCameraView, &invP._11, 64);
		memcpy(in.ClipToPrevClip, &clipToPrev._11, 64);
		memcpy(in.PrevClipToClip, &prevToClip._11, 64);

		// UNOFFICIAL 2026-12-27: Always capture PreHud when UseHudless is on. When Vulkan ReShade post-capture is active,
		// defer CopyToShared until OnPresent merges (PreHud, PostHudPreReShade, PostReShade) into a ReShade-matched HUDLess.
		const bool reShadeMergePath = detail::sOverlayPresenter && detail::sCaptureReShade && ReShadeIntegration::IsVulkanActive() && detail::sPostReShadeActive;
		if (detail::sUseHudless) {
			Upscaler::CaptureFrameGenHudless(dev, renderTarget, !reShadeMergePath);
		}
	}

	// Called inside FrameSplit::PresentHook (Render.cpp). Owns the call(s) to origPresent.
	inline HRESULT OnPresent(IDirect3DDevice9* dev, const RECT* src, const RECT* dst, HWND hwnd, const RGNDATA* dirty, PresentFn origPresent) {
		if (!dev || !origPresent) return S_OK;
		if (detail::sInSyntheticPresent) {
			return origPresent(dev, src, dst, hwnd, dirty);
		}
		if (!detail::sEnabled && detail::sQueueCount == 0) {
			detail::sHasPostTonemap = false;
			return origPresent(dev, src, dst, hwnd, dirty);
		}

		if (!detail::sGameHwnd) {
			D3DDEVICE_CREATION_PARAMETERS cp = {};
			if (SUCCEEDED(dev->GetCreationParameters(&cp)) && cp.hFocusWindow) detail::sGameHwnd = cp.hFocusWindow;
			else if (hwnd) detail::sGameHwnd = hwnd;
		}

		// ---- Fast path: 64-bit independent Vulkan swapchain flip-metering presenter inside NvrDlssHelper.exe ----
		if (detail::sOverlayPresenter) {
			if (detail::sQueueCount > 0) detail::DrainAllQueued(dev, origPresent, false, 0.0);
			detail::sBackbufferFrameId++;
			const int64_t nowQpc = detail::NowQpc();
			if (detail::sLastRealPresentQpc > 0) {
				const double dtMs = detail::QpcToMs(nowQpc - detail::sLastRealPresentQpc);
				if (dtMs >= 2.0 && dtMs <= 100.0) detail::sAvgRealFrameMs = detail::sAvgRealFrameMs * 0.85 + dtMs * 0.15;
			}
			detail::sLastRealPresentQpc = nowQpc;
			if (!detail::sLogWindowStartQpc) detail::sLogWindowStartQpc = nowQpc;

			const UInt64 curFn = TheFrameRateManager ? TheFrameRateManager->FrameNumber : 0;
			const bool validWorldFrame = detail::sEnabled && detail::sHasPostTonemap && !detail::sInMenuOrCut &&
				!ReShadeIntegration::IsOverlayOpen() &&
				(curFn == 0 || detail::sPostTonemapFrame == curFn);
			detail::sHasPostTonemap = false;

			if (!validWorldFrame || !Upscaler::FrameGenReady()) {
				detail::sPendingPostReShade = false;
				ReShadeIntegration::DisablePostReShadeCapture();
				detail::SyncOverlayState(false, true, detail::PackedPresentMode());
				detail::sNeedsHistoryPrime = true;
				return origPresent(dev, src, dst, hwnd, dirty);
			}

			// UNOFFICIAL 2026-12-26: When ReShade runs as a Vulkan layer under DXVK, submit origPresent first, then
			// IMMEDIATELY wait (~0.5-1.5ms) for reshade_finish_effects to copy the post-ReShade backbuffer and kick
			// off DLSS-G RIGHT HERE inside OnPresent (BEFORE RTSS's Front-Edge Sync sleep and BEFORE Main::Update!).
			// That shaves ~8-12ms of dead input latency AND lets DLSS-G's 5.5ms GPU work run in parallel with RTSS
			// sleep + Main::Update so the 64-bit presenter hits semWait=0.00ms with zero 60Hz pulsing chop.
			if (detail::sCaptureReShade && ReShadeIntegration::IsVulkanActive() && TheRenderManager && TheRenderManager->width > 0 && TheRenderManager->height > 0) {
				uint32_t prevPresent = 0, prevCapture = 0;
				if (ReShadeIntegration::PreparePostReShadeCapture(dev, TheRenderManager->width, TheRenderManager->height, prevPresent, prevCapture)) {
					if (detail::sUseHudless) {
						IDirect3DSurface9* preRsBb = nullptr;
						if (SUCCEEDED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &preRsBb)) && preRsBb) {
							Upscaler::CaptureFrameGenPostHud(dev, preRsBb);
							preRsBb->Release();
						}
					}
					const HRESULT hr = origPresent(dev, src, dst, hwnd, dirty);
					bool effectsOff = false;
					IDirect3DSurface9* rsSurf = ReShadeIntegration::WaitPostReShadeSurface(prevPresent, prevCapture, 16, effectsOff);
					if (rsSurf && Upscaler::FrameGenReady()) {
						detail::sPostReShadeActive = true;
						detail::sFrameIn.BackbufferFrameId = detail::sBackbufferFrameId;
						detail::sFrameIn.Reset = detail::sFrameIn.Reset || detail::sNeedsHistoryPrime;
						const bool mergedHudless = detail::sUseHudless &&
							Upscaler::MergeFrameGenHudlessWithReShade(dev, ReShadeIntegration::GetPostReShadeTexture());
						detail::sFrameIn.UseHudless = mergedHudless;

						IDirect3DSurface9* dummySurfs[3] = {};
						UInt32 interpCount = 0;
						bool disabledByDlssg = false;
						const bool ok = Upscaler::EvaluateFrameGen(dev, rsSurf, detail::sFrameIn, dummySurfs, interpCount, disabledByDlssg, true);
						if (ok) {
							if (detail::sNeedsHistoryPrime) detail::sNeedsHistoryPrime = false;
							if (disabledByDlssg) detail::sDlssgDisabledFrames++;
							detail::SyncOverlayState(true, true, detail::PackedPresentMode());
							Upscaler::WaitFrameGenBackpressure(detail::sPacing >= 2 ? 2u : 1u);

							detail::sRealFrames++;
							detail::sLogWindowReal++;
							detail::sGenFrames += interpCount;
							const double winSec = detail::QpcToMs(nowQpc - detail::sLogWindowStartQpc) / 1000.0;
							if (detail::sRealFrames == 1 || (winSec >= 5.0 && detail::sLogWindowReal >= 30)) {
								detail::sLastLogFrame = curFn;
								UInt32 maxMfg = 0, gpuUs = 0, caps = 0, ovReady = 0, fpsX10 = 0, p99Us = 0;
								Upscaler::FrameGenReady(&maxMfg, &gpuUs, &caps);
								Upscaler::ReadFrameGenPresenterStats(ovReady, fpsX10, p99Us);
								const UInt32 activeBe = (caps >> 8) & 0xFFu;
								const char* beName = activeBe == 2 ? "fsr31" : (activeBe == 1 ? "dlssg" : (detail::sBackend == 2 ? "fsr31" : "dlssg"));
								const double realFps = winSec > 0.05 ? ((double)detail::sLogWindowReal / winSec) : (1000.0 / (std::max)(detail::sAvgRealFrameMs, 1.0));
								Logger::Log("UNOFFICIAL FrameGen [%s]: %ux OVERLAY (ready=%u, max %ux) | real %.1f FPS -> scanout %.1f FPS (p99 %.2f ms) | %llu gen / %llu real | helper FG %.2f ms avg | reshade=on-imm hudless=%s pm=%u pacing=%d",
									beName, (unsigned)(interpCount + 1u), (unsigned)ovReady, (unsigned)(maxMfg + 1u),
									realFps, (double)fpsX10 / 10.0, (double)p99Us / 1000.0,
									(unsigned long long)detail::sGenFrames, (unsigned long long)detail::sRealFrames,
									(double)gpuUs / 1000.0,
									mergedHudless ? "on-rs" : "off",
									(unsigned)detail::sPresentMode, detail::sPacing);
								detail::sLogWindowStartQpc = nowQpc;
								detail::sLogWindowReal = 0;
								detail::sLogWindowPresented = 0;
							}
						} else {
							detail::SyncOverlayState(false, true, detail::PackedPresentMode());
						}
					} else if (effectsOff && Upscaler::FrameGenReady()) {
						detail::sPostReShadeActive = false;
						IDirect3DSurface9* bb = nullptr;
						if (SUCCEEDED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) {
							detail::sFrameIn.BackbufferFrameId = detail::sBackbufferFrameId;
							detail::sFrameIn.Reset = detail::sFrameIn.Reset || detail::sNeedsHistoryPrime;
							detail::sFrameIn.UseHudless = detail::sUseHudless;
							IDirect3DSurface9* dummySurfs[3] = {};
							UInt32 interpCount = 0;
							bool disabledByDlssg = false;
							if (Upscaler::EvaluateFrameGen(dev, bb, detail::sFrameIn, dummySurfs, interpCount, disabledByDlssg, true)) {
								if (detail::sNeedsHistoryPrime) detail::sNeedsHistoryPrime = false;
								detail::SyncOverlayState(true, true, detail::PackedPresentMode());
								Upscaler::WaitFrameGenBackpressure(detail::sPacing >= 2 ? 2u : 1u);
							} else {
								detail::SyncOverlayState(false, true, detail::PackedPresentMode());
							}
							bb->Release();
						}
					} else {
						detail::SyncOverlayState(false, true, detail::PackedPresentMode());
					}
					return hr;
				}
			}
			detail::sPostReShadeActive = false;
			ReShadeIntegration::DisablePostReShadeCapture();

			IDirect3DSurface9* bb = nullptr;
			bool fgSubmitted = false;
			if (SUCCEEDED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) {
				detail::sFrameIn.BackbufferFrameId = detail::sBackbufferFrameId;
				detail::sFrameIn.Reset = detail::sFrameIn.Reset || detail::sNeedsHistoryPrime;

				IDirect3DSurface9* dummySurfs[3] = {};
				UInt32 interpCount = 0;
				bool disabledByDlssg = false;
				const bool ok = Upscaler::EvaluateFrameGen(dev, bb, detail::sFrameIn, dummySurfs, interpCount, disabledByDlssg, true);
				bb->Release();

				if (ok) {
					fgSubmitted = true;
					if (detail::sNeedsHistoryPrime) detail::sNeedsHistoryPrime = false;
					if (disabledByDlssg) detail::sDlssgDisabledFrames++;
					detail::SyncOverlayState(true, true, detail::PackedPresentMode());

					detail::sRealFrames++;
					detail::sLogWindowReal++;
					detail::sGenFrames += interpCount;
					const double winSec = detail::QpcToMs(nowQpc - detail::sLogWindowStartQpc) / 1000.0;
					if (detail::sRealFrames == 1 || (winSec >= 5.0 && detail::sLogWindowReal >= 30)) {
						detail::sLastLogFrame = curFn;
						UInt32 maxMfg = 0, gpuUs = 0, caps = 0, ovReady = 0, fpsX10 = 0, p99Us = 0;
						Upscaler::FrameGenReady(&maxMfg, &gpuUs, &caps);
						Upscaler::ReadFrameGenPresenterStats(ovReady, fpsX10, p99Us);
						const UInt32 activeBe = (caps >> 8) & 0xFFu;
						const char* beName = activeBe == 2 ? "fsr31" : (activeBe == 1 ? "dlssg" : (detail::sBackend == 2 ? "fsr31" : "dlssg"));
						const double realFps = winSec > 0.05 ? ((double)detail::sLogWindowReal / winSec) : (1000.0 / (std::max)(detail::sAvgRealFrameMs, 1.0));
						Logger::Log("UNOFFICIAL FrameGen [%s]: %ux OVERLAY (ready=%u, max %ux) | real %.1f FPS -> scanout %.1f FPS (p99 %.2f ms) | %llu gen / %llu real | helper FG %.2f ms avg | hudless=%s pm=%u pacing=%d",
							beName, (unsigned)(interpCount + 1u), (unsigned)ovReady, (unsigned)(maxMfg + 1u),
							realFps, (double)fpsX10 / 10.0, (double)p99Us / 1000.0,
							(unsigned long long)detail::sGenFrames, (unsigned long long)detail::sRealFrames,
							(double)gpuUs / 1000.0,
							detail::sUseHudless ? "on" : "off", (unsigned)detail::sPresentMode, detail::sPacing);
						detail::sLogWindowStartQpc = nowQpc;
						detail::sLogWindowReal = 0;
						detail::sLogWindowPresented = 0;
					}
				} else {
					detail::SyncOverlayState(false, true, detail::PackedPresentMode());
				}
			}
			// Normal single D3D9 present underneath (zero stall, zero readback), then apply ring backpressure
			// right before Main::Update so fast GPUs never overflow the 5-slot presenter ring when real FPS > Hz/mult.
			const HRESULT hr = origPresent(dev, src, dst, hwnd, dirty);
			if (fgSubmitted) {
				Upscaler::WaitFrameGenBackpressure(detail::sPacing >= 2 ? 2u : 1u);
			}
			return hr;
		}
		detail::SyncOverlayState(false, false, detail::PackedPresentMode());

		// ---- Legacy fallback path: D3D9 main-thread PresentHook (keeps Vulkan ReShade on top) ----
		// CRITICAL: Always grab and preserve the incoming real Backbuffer (frame N+1) BEFORE draining any queued
		// frame(s) from frame N onto the Backbuffer! Otherwise DrainAllQueued overwrites bb with frame N and
		// permanently freezes 3x/4x MFG on a stale frame.
		IDirect3DSurface9* bb = nullptr;
		const bool haveBb = SUCCEEDED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb != nullptr;
		D3DSURFACE_DESC bbDesc = {};
		const bool haveDesc = haveBb && SUCCEEDED(bb->GetDesc(&bbDesc)) && bbDesc.Width > 0 && bbDesc.Height > 0;
		bool savedIncoming = false;
		if (haveDesc && detail::EnsureSurfaces(dev, bbDesc.Width, bbDesc.Height, bbDesc.Format)) {
			savedIncoming = detail::CopySurface(dev, bb, detail::sIncomingReal.surf);
		}

		// Now safely drain any leftover queued real frame from N-1 onto bb (frame N+1 is safe inside sIncomingReal).
		if (detail::sQueueCount > 0) {
			const double drainPace = (detail::sPacing == 2) ? 6.0 : 0.0;
			detail::DrainAllQueued(dev, origPresent, drainPace > 0.0, drainPace);
			// Restore frame N+1 back onto bb if we fall back to vanilla Present below.
			if (savedIncoming && bb) {
				detail::CopySurface(dev, detail::sIncomingReal.surf, bb);
			}
		}

		detail::sBackbufferFrameId++;
		const int64_t nowQpc = detail::NowQpc();
		if (detail::sLastRealPresentQpc > 0) {
			const double dtMs = detail::QpcToMs(nowQpc - detail::sLastRealPresentQpc);
			if (dtMs >= 2.0 && dtMs <= 100.0) {
				detail::sAvgRealFrameMs = detail::sAvgRealFrameMs * 0.85 + dtMs * 0.15;
			}
		}
		detail::sLastRealPresentQpc = nowQpc;
		if (!detail::sLogWindowStartQpc) detail::sLogWindowStartQpc = nowQpc;

		const UInt64 curFn = TheFrameRateManager ? TheFrameRateManager->FrameNumber : 0;
		const bool validWorldFrame = detail::sEnabled && detail::sHasPostTonemap && !detail::sInMenuOrCut &&
			(curFn == 0 || detail::sPostTonemapFrame == curFn);
		detail::sHasPostTonemap = false;

		if (!validWorldFrame || !savedIncoming || !Upscaler::FrameGenReady()) {
			detail::sNeedsHistoryPrime = true;
			if (bb) bb->Release();
			detail::sPresentedTotal++;
			detail::sLogWindowPresented++;
			return origPresent(dev, src, dst, hwnd, dirty);
		}

		detail::sFrameIn.BackbufferFrameId = detail::sBackbufferFrameId;
		detail::sFrameIn.Reset = detail::sNeedsHistoryPrime;

		IDirect3DSurface9* interpSurfs[3] = {};
		UInt32 interpCount = 0;
		bool disabledByDlssg = false;
		const bool ok = Upscaler::EvaluateFrameGen(dev, detail::sIncomingReal.surf, detail::sFrameIn, interpSurfs, interpCount, disabledByDlssg, false);

		// First frame after reset only primes DLSS-G's internal history; show the real frame directly.
		if (!ok || interpCount == 0 || detail::sNeedsHistoryPrime || disabledByDlssg) {
			if (ok && detail::sNeedsHistoryPrime) detail::sNeedsHistoryPrime = false;
			if (disabledByDlssg) detail::sDlssgDisabledFrames++;
			if (bb) bb->Release();
			detail::sPresentedTotal++;
			detail::sLogWindowPresented++;
			return origPresent(dev, src, dst, hwnd, dirty);
		}

		// Swap sIncomingReal <-> sSavedReal (zero extra copy; sSavedReal now holds genuine real frame N+1).
		std::swap(detail::sIncomingReal, detail::sSavedReal);

		// Copy any extra MFG outputs (for 3x / 4x) into dedicated surfaces before returning.
		for (UInt32 i = 1; i < interpCount && i <= 2; ++i) {
			if (!detail::CopySurface(dev, interpSurfs[i], detail::sSavedExtra[i - 1].surf)) {
				interpCount = i;
				break;
			}
		}

		// Present interpolated frame 0 immediately on this Present call.
		HRESULT hr = S_OK;
		if (detail::CopySurface(dev, interpSurfs[0], bb)) {
			detail::sInSyntheticPresent = true;
			hr = origPresent(dev, src, dst, hwnd, dirty);
			detail::sInSyntheticPresent = false;
			detail::sPresentedTotal++;
			detail::sLogWindowPresented++;
		} else {
			detail::CopySurface(dev, detail::sSavedReal.surf, bb);
			bb->Release();
			detail::sPresentedTotal++;
			detail::sLogWindowPresented++;
			return origPresent(dev, src, dst, hwnd, dirty);
		}
		bb->Release();

		// Queue remaining MFG frames (if 3x/4x) followed by the saved real frame for paced mid-frame presentation.
		const double stepMs = detail::sAvgRealFrameMs / (double)(interpCount + 1u);
		const int64_t baseQpc = detail::NowQpc();
		detail::sQueueHead = 0;
		detail::sQueueCount = 0;
		auto enqueue = [&](IDirect3DSurface9* s, double delayMs) {
			if (detail::sQueueCount >= 4) return;
			detail::PendingItem& it = detail::sQueue[(detail::sQueueHead + detail::sQueueCount) & 3];
			it.surf = s;
			it.dueQpc = baseQpc + detail::MsToQpc(delayMs);
			it.hasRects = (src != nullptr && dst != nullptr);
			if (it.hasRects) { it.srcRect = *src; it.dstRect = *dst; }
			it.hwnd = hwnd;
			detail::sQueueCount++;
		};
		for (UInt32 i = 1; i < interpCount && i <= 2; ++i) {
			enqueue(detail::sSavedExtra[i - 1].surf, stepMs * (double)i);
		}
		enqueue(detail::sSavedReal.surf, stepMs * (double)interpCount);

		detail::sRealFrames++;
		detail::sLogWindowReal++;
		detail::sGenFrames += interpCount;
		const double winSec = detail::QpcToMs(nowQpc - detail::sLogWindowStartQpc) / 1000.0;
		if (detail::sRealFrames == 1 || (winSec >= 5.0 && detail::sLogWindowReal >= 30)) {
			detail::sLastLogFrame = curFn;
			UInt32 maxMfg = 0, gpuUs = 0;
			Upscaler::FrameGenReady(&maxMfg, &gpuUs);
			const double realFps = winSec > 0.05 ? ((double)detail::sLogWindowReal / winSec) : (1000.0 / (std::max)(detail::sAvgRealFrameMs, 1.0));
			const double presFps = winSec > 0.05 ? ((double)detail::sLogWindowPresented / winSec) : (realFps * (double)(interpCount + 1u));
			Logger::Log("UNOFFICIAL FrameGen: %ux active (max %ux) | real %.1f FPS -> presented %.1f FPS | %llu gen / %llu real (suppressed %llu) | helper FG %.2f ms avg | hudless=%s pacing=%d",
				(unsigned)(interpCount + 1u), (unsigned)(maxMfg + 1u),
				realFps, presFps,
				(unsigned long long)detail::sGenFrames, (unsigned long long)detail::sRealFrames,
				(unsigned long long)detail::sDlssgDisabledFrames,
				(double)gpuUs / 1000.0,
				detail::sUseHudless ? "on" : "off", detail::sPacing);
			detail::sLogWindowStartQpc = nowQpc;
			detail::sLogWindowReal = 0;
			detail::sLogWindowPresented = 0;
		}
		return hr;
	}

	inline void ReleaseDeviceResources() {
		detail::ReleaseResources();
		detail::sHasPostTonemap = false;
		detail::sNeedsHistoryPrime = true;
		detail::sHasPrevVP = false;
	}

	inline void Shutdown() {
		Upscaler::SetFrameGenWanted(false);
		detail::sPendingPostReShade = false;
		detail::sPostReShadeActive = false;
		ReShadeIntegration::DisablePostReShadeCapture();
		detail::SyncOverlayState(false, false, 0);
		NvrVkSwapProxy::DetachHelper();
		detail::DestroyHostOverlayHwnd();
		detail::ReleaseResources();
		detail::sHasPostTonemap = false;
		detail::sNeedsHistoryPrime = true;
		detail::sHasPrevVP = false;
	}

} // namespace FrameGen
