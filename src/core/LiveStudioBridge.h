#pragma once
#include "TestTools.h"

// UNOFFICIAL 2026-12-26: FNV Live Engine Studio cross-DLL bridge (TEST builds only; 0 bytes in Release builds).
// Exposes a versioned plain-C ABI vtable (LiveStudioApi) over xNVSE messaging (kLinkLiveStudio = 0x4E560003) so
// NVRAutoTest.dll's Named Pipe daemon can interactively capture framebuffers/G-buffers, query scene meshes & materials,
// raycast/inspect pixels, toggle VS settings, hot-reload shaders/materials, introspect ImGui widgets, profile GPU passes,
// trigger RenderDoc, and run anomaly watches in real time.

#include <cstdint>
#include <cstddef>

namespace LiveStudio {

	constexpr uint32_t kLinkLiveStudio = 0x4E560003u;
	constexpr uint32_t kAbiVersion     = 1u;

	enum TargetMask : uint32_t {
		kTargetFinal    = 1u << 0, // backbuffer after HUD + ImGui (PNG)
		kTargetPreHud   = 1u << 1, // post-effects scene before HUD (PNG)
		kTargetAlbedo   = 1u << 2, // COLOR1 diffuse albedo G-buffer (PNG)
		kTargetNormal   = 1u << 3, // COLOR2 bumped normal/rough/metal G-buffer (PNG)
		kTargetSmooth   = 1u << 4, // COLOR3 smooth normal/distance G-buffer (PNG)
		kTargetWorldHdr = 1u << 5, // pre-tonemap HDR source surface (PNG tonemapped clamp)
	};

	struct LiveStudioApi {
		uint32_t abiVersion;
		int (*GetStatus)(char* out, size_t cap);
		int (*SetSetting)(const char* section, const char* key, const char* value, char* out, size_t cap);
		int (*SetEffect)(const char* name, int enabled, char* out, size_t cap);
		int (*ReloadShaders)(char* out, size_t cap);
		int (*ReloadMaterials)(char* out, size_t cap);
		int (*RequestShot)(const char* outDir, const char* slug, uint32_t targetMask);
		int (*PollShot)(char* out, size_t cap);
		int (*QueryScene)(float maxRadius, const char* filter, int onscreenOnly, int maxResults, char* out, size_t cap);
		int (*FrameObject)(const char* target, float dist, float yawDeg, float pitchDeg, char* out, size_t cap);
		int (*InspectPixel)(int x, int y, char* out, size_t cap);
		int (*TriggerRenderDoc)(const char* pathTemplate, char* out, size_t cap);
		int (*StartProfile)(int frames);
		int (*PollProfile)(char* out, size_t cap);
		int (*CancelProfile)();
		int (*GetUiTree)(char* out, size_t cap);
		int (*InjectText)(const char* utf8);
		int (*SetMenuOpen)(int open, const char* page);
		int (*FeedMouse)(float x, float y, int hasPos, int buttonMask, float wheelDelta, int active);
		int (*FeedKey)(int vk, int down);
		int (*StartAnomalyWatch)(int maxFrames, float spikeThresh, const char* outDir);
		int (*PollAnomalyWatch)(char* out, size_t cap);
		int (*CancelAnomalyWatch)();
	};

	struct Handshake {
		uint32_t             size;
		uint32_t             abiVersion;
		const LiveStudioApi* api;
	};

} // namespace LiveStudio

#if NVR_TEST_TOOLS

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "CapturedNormals.h"
#include "EffectSelfTestCore.h"
#include "GpuDebug.h"
#include "GpuDrivenWorld.h"
#include "GpuProfiler.h"
#include "ImGuiManager.h"
#include "MaterialEditor.h"
#include "NvrBuildCommit.h"

namespace LiveStudioBridge {

	inline std::string EscJson(const std::string& s) {
		std::string o;
		o.reserve(s.size() + 8);
		for (unsigned char c : s) {
			if (c == '"') o += "\\\"";
			else if (c == '\\') o += "\\\\";
			else if (c == '\n') o += "\\n";
			else if (c == '\r') o += "\\r";
			else if (c == '\t') o += "\\t";
			else if (c >= 32) o.push_back((char)c);
		}
		return o;
	}

	inline double SafeJsonFloat(double v) {
		return std::isfinite(v) ? v : 0.0;
	}

	inline int CopyOut(const std::string& src, char* out, size_t cap) {
		if (!out || cap == 0) return -1;
		if (src.size() >= cap) {
			const char* fallback = "{\"ok\":false,\"error\":\"response_exceeded_buffer\"}";
			const size_t fn = (std::min)(strlen(fallback), cap - 1u);
			memcpy(out, fallback, fn);
			out[fn] = '\0';
			return (int)fn;
		}
		memcpy(out, src.data(), src.size());
		out[src.size()] = '\0';
		return (int)src.size();
	}

	// ---- Shot Capture State (render-thread owned, synchronized via mutex/atomics) -------------------------------------------
	struct ShotState {
		std::mutex  mtx;
		bool        pending = false;
		bool        done = false;
		uint32_t    wantMask = 0u;
		uint32_t    capturedMask = 0u;
		uint64_t    captureFrame = 0u;
		std::string outDir;
		std::string slug;
		std::map<std::string, std::string> files;
		std::string error;
		SelfTestCore::ShotReader reader;
	};
	inline ShotState gShot;
	inline std::atomic<uint64_t> gRenderFrameSeq{ 0u };

	// ---- GPU Profile Capture State ------------------------------------------------------------------------------------------
	struct ProfileState {
		std::mutex mtx;
		bool       active = false;
		bool       done = false;
		int        targetFrames = 60;
		int        framesSeen = 0;
		bool       prevEnabled = false;
		bool       prevProbe = false;
		void     (*prevOnSample)(const char*, double) = nullptr;
		double     startMs = 0.0;
		double     endMs = 0.0;
		std::map<std::string, std::vector<double>> samples;
		std::string resultJson;
	};
	inline ProfileState gProf;

	// ---- Anomaly Watch State ------------------------------------------------------------------------------------------------
	struct AnomalyState {
		std::mutex mtx;
		bool       active = false;
		bool       done = false;
		bool       triggered = false;
		int        maxFrames = 180;
		int        framesSeen = 0;
		float      spikeThresh = 0.08f;
		std::string outDir;
		std::string triggerReason;
		std::string badImagePath;
		std::string prevImagePath;
		std::vector<unsigned> prevBgra;
		unsigned   prevW = 0, prevH = 0;
		double     prevLuma = -1.0;
		int        worstTileX = 0, worstTileY = 0;
		SelfTestCore::ShotReader reader;
	};
	inline AnomalyState gAnom;

	inline double NowMs() {
		static LARGE_INTEGER freq = {};
		if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
		LARGE_INTEGER now = {};
		QueryPerformanceCounter(&now);
		return 1000.0 * (double)now.QuadPart / (double)freq.QuadPart;
	}

	inline double ProcessVaUsedMb() {
		MEMORYSTATUSEX ms = {};
		ms.dwLength = sizeof(ms);
		if (!GlobalMemoryStatusEx(&ms)) return 0.0;
		return (double)(ms.ullTotalVirtual - ms.ullAvailVirtual) / (1024.0 * 1024.0);
	}

	inline void ProfileSampleCallback(const char* name, double ms) {
		void (*prev)(const char*, double) = nullptr;
		{
			std::lock_guard<std::mutex> lk(gProf.mtx);
			prev = gProf.prevOnSample;
			if (name && gProf.active && std::isfinite(ms)) gProf.samples[name].push_back(ms);
		}
		if (prev) prev(name, ms);
	}

	inline void OnDeviceLost() {
		{
			std::lock_guard<std::mutex> lk(gShot.mtx);
			gShot.reader.Release();
		}
		{
			std::lock_guard<std::mutex> lk(gAnom.mtx);
			gAnom.reader.Release();
		}
	}

	inline bool SaveSurfacePng(IDirect3DDevice9* dev, IDirect3DSurface9* surf, const std::string& path) {
		if (!dev || !surf || path.empty()) return false;
		std::vector<unsigned> bgra;
		unsigned w = 0, h = 0;
		if (!gShot.reader.Read(dev, surf, bgra, w, h) || w == 0 || h == 0) return false;
		std::error_code ec;
		const std::filesystem::path fp(path);
		if (fp.has_parent_path()) std::filesystem::create_directories(fp.parent_path(), ec);
		return SelfTestCore::SavePng(path.c_str(), w, h, bgra);
	}

	inline void AnalyzeFrameForAnomaly(const std::vector<unsigned>& bgra, unsigned w, unsigned h,
	                                   double& outMeanLuma, double& outGreenFrac, int& outWorstX, int& outWorstY, double& outMaxDelta) {
		outMeanLuma = 0.0;
		outGreenFrac = 0.0;
		outWorstX = (int)(w / 2);
		outWorstY = (int)(h / 2);
		outMaxDelta = 0.0;
		if (w == 0 || h == 0 || bgra.size() < (size_t)w * h) return;
		const unsigned step = 4u;
		double sumL = 0.0;
		unsigned cnt = 0u, greenCnt = 0u;
		const bool hasPrev = (gAnom.prevW == w && gAnom.prevH == h && gAnom.prevBgra.size() == bgra.size());
		for (unsigned y = 0; y < h; y += step) {
			for (unsigned x = 0; x < w; x += step) {
				const unsigned px = bgra[(size_t)y * w + x];
				const int r = (int)((px >> 16) & 0xFF);
				const int g = (int)((px >> 8) & 0xFF);
				const int b = (int)(px & 0xFF);
				const double l = (0.2126 * r + 0.7152 * g + 0.0722 * b) / 255.0;
				sumL += l;
				++cnt;
				if (g > 150 && g > r * 2 + 40 && g > b * 2 + 40) ++greenCnt;
				if (hasPrev) {
					const unsigned p2 = gAnom.prevBgra[(size_t)y * w + x];
					const double d = (fabs((double)r - (double)((p2 >> 16) & 0xFF)) +
					                  fabs((double)g - (double)((p2 >> 8) & 0xFF)) +
					                  fabs((double)b - (double)(p2 & 0xFF))) / (3.0 * 255.0);
					if (d > outMaxDelta) {
						outMaxDelta = d;
						outWorstX = (int)x;
						outWorstY = (int)y;
					}
				}
			}
		}
		if (cnt > 0) {
			outMeanLuma = sumL / (double)cnt;
			outGreenFrac = (double)greenCnt / (double)cnt;
		}
	}

	// Called on render thread at Render.cpp:8391 (post-effects, pre-HUD)
	inline void TickPreHud(IDirect3DDevice9* dev, IDirect3DSurface9* outputSurface) {
		if (!dev) return;
		const uint64_t seq = gRenderFrameSeq.fetch_add(1u, std::memory_order_relaxed) + 1u;

		// 1. Pre-HUD & G-buffer shot targets
		{
			std::lock_guard<std::mutex> lk(gShot.mtx);
			if (gShot.pending && !gShot.done) {
				if (gShot.captureFrame == 0u) gShot.captureFrame = seq;
				auto tryCap = [&](uint32_t bit, const char* key, IDirect3DSurface9* surf) {
					if ((gShot.wantMask & bit) && !(gShot.capturedMask & bit)) {
						const std::string path = gShot.outDir + "\\" + gShot.slug + "_" + key + ".png";
						if (surf && SaveSurfacePng(dev, surf, path)) {
							gShot.files[key] = path;
						} else {
							if (!gShot.error.empty()) gShot.error += "; ";
							gShot.error += std::string(key) + (surf ? " save failed" : " surface unavailable");
						}
						gShot.capturedMask |= bit;
					}
				};
				tryCap(LiveStudio::kTargetPreHud,   "prehud", outputSurface);
				tryCap(LiveStudio::kTargetAlbedo,   "albedo", CapturedNormals::AlbedoSurface);
				tryCap(LiveStudio::kTargetNormal,   "normal", CapturedNormals::MaterialSurface);
				tryCap(LiveStudio::kTargetSmooth,   "smooth", CapturedNormals::TextureSurface);
				tryCap(LiveStudio::kTargetWorldHdr, "world",  TheTextureManager ? TheTextureManager->SourceSurface : nullptr);
				if ((gShot.wantMask & ~LiveStudio::kTargetFinal) == (gShot.capturedMask & ~LiveStudio::kTargetFinal) &&
				    !(gShot.wantMask & LiveStudio::kTargetFinal)) {
					gShot.pending = false;
					gShot.done = true;
				}
			}
		}

		// 2. Anomaly Watch (samples every 2nd frame for low overhead)
		{
			std::lock_guard<std::mutex> lk(gAnom.mtx);
			if (gAnom.active && !gAnom.done && outputSurface) {
				gAnom.framesSeen++;
				if ((gAnom.framesSeen & 1) == 0) {
					std::vector<unsigned> bgra;
					unsigned w = 0, h = 0;
					if (gAnom.reader.Read(dev, outputSurface, bgra, w, h) && w > 0 && h > 0) {
						double meanL = 0.0, greenFrac = 0.0, maxDelta = 0.0;
						int wx = 0, wy = 0;
						AnalyzeFrameForAnomaly(bgra, w, h, meanL, greenFrac, wx, wy, maxDelta);
						std::string reason;
						if (meanL < 0.008) reason = "BLACK_FRAME";
						else if (meanL > 0.98) reason = "WHITEOUT_FRAME";
						else if (greenFrac > 0.04) reason = "GREEN_CORRUPTION";
						else if (gAnom.prevLuma >= 0.0 && fabs(meanL - gAnom.prevLuma) > gAnom.spikeThresh) reason = "LUMA_SPIKE";

						if (!reason.empty()) {
							gAnom.triggered = true;
							gAnom.triggerReason = reason;
							gAnom.worstTileX = wx;
							gAnom.worstTileY = wy;
							std::error_code ec;
							std::filesystem::create_directories(gAnom.outDir, ec);
							gAnom.badImagePath = gAnom.outDir + "\\anomaly_bad.png";
							SelfTestCore::SavePng(gAnom.badImagePath.c_str(), w, h, bgra);
							if (!gAnom.prevBgra.empty()) {
								gAnom.prevImagePath = gAnom.outDir + "\\anomaly_prev.png";
								SelfTestCore::SavePng(gAnom.prevImagePath.c_str(), gAnom.prevW, gAnom.prevH, gAnom.prevBgra);
							}
							gAnom.active = false;
							gAnom.done = true;
						} else {
							gAnom.prevBgra = std::move(bgra);
							gAnom.prevW = w; gAnom.prevH = h;
							gAnom.prevLuma = meanL;
						}
					}
				}
				if (gAnom.active && gAnom.framesSeen >= gAnom.maxFrames) {
					gAnom.active = false;
					gAnom.done = true;
				}
			}
		}

		// 3. GPU Profile frame counter
		{
			std::lock_guard<std::mutex> lk(gProf.mtx);
			if (gProf.active && !gProf.done) {
				gProf.framesSeen++;
				if (gProf.framesSeen >= gProf.targetFrames) {
					gProf.endMs = NowMs();
					GpuTimer::OnSample = gProf.prevOnSample;
					GpuTimer::Enabled = gProf.prevEnabled;
					GpuTimer::ProbeActive = gProf.prevProbe;
					const double wallMs = (std::max)(1.0, gProf.endMs - gProf.startMs);
					const double avgFrameMs = wallMs / (double)(std::max)(1, gProf.framesSeen);
					const auto& gdw = GpuDrivenWorld::GetStats();
					std::string j = "{\"ok\":true,\"frames\":";
					j += std::to_string(gProf.framesSeen);
					char hdr[256];
					snprintf(hdr, sizeof(hdr), ",\"wall_ms\":%.2f,\"avg_frame_ms\":%.3f,\"fps\":%.2f,\"gdw_claimed\":%u,\"gdw_fallback\":%u,\"gdw_begin_ms\":%.3f,\"gdw_render_ms\":%.3f,\"passes\":[",
						wallMs, avgFrameMs, 1000.0 / avgFrameMs, gdw.claimed, gdw.fallbackPasses, gdw.beginMs, gdw.renderMs);
					j += hdr;
					bool first = true;
					for (auto& kv : gProf.samples) {
						auto& v = kv.second;
						if (v.empty()) continue;
						std::sort(v.begin(), v.end());
						double sum = 0.0;
						for (double x : v) sum += x;
						const double avg = sum / (double)v.size();
						const double p50 = v[v.size() / 2];
						const double p95 = v[(v.size() * 95) / 100];
						if (!first) j += ',';
						first = false;
						char pbuf[192];
						j += "{\"name\":\""; j += EscJson(kv.first); j += "\",";
						snprintf(pbuf, sizeof(pbuf), "\"n\":%zu,\"avg_ms\":%.4f,\"p50_ms\":%.4f,\"p95_ms\":%.4f}", v.size(), avg, p50, p95);
						j += pbuf;
					}
					j += "]}";
					gProf.resultJson = std::move(j);
					gProf.active = false;
					gProf.done = true;
				}
			}
		}
	}

	// Called on render thread at Render.cpp:8477 (right after ImGuiManager::Render())
	inline void TickPostImGui(IDirect3DDevice9* dev) {
		if (!dev) return;
		std::lock_guard<std::mutex> lk(gShot.mtx);
		if (!gShot.pending || gShot.done) return;
		const bool needPreHud = (gShot.wantMask & ~LiveStudio::kTargetFinal) != 0u;
		if (needPreHud && gShot.captureFrame == 0u) return; // wait until TickPreHud captures the same frame first
		if ((gShot.wantMask & LiveStudio::kTargetFinal) && !(gShot.capturedMask & LiveStudio::kTargetFinal)) {
			IDirect3DSurface9* bb = nullptr;
			if (SUCCEEDED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) {
				const std::string path = gShot.outDir + "\\" + gShot.slug + ".png";
				if (SaveSurfacePng(dev, bb, path)) gShot.files["final"] = path;
				else {
					if (!gShot.error.empty()) gShot.error += "; ";
					gShot.error += "backbuffer read/save failed";
				}
				bb->Release();
			} else {
				if (!gShot.error.empty()) gShot.error += "; ";
				gShot.error += "GetBackBuffer failed";
			}
			gShot.capturedMask |= LiveStudio::kTargetFinal;
			if ((gShot.wantMask & gShot.capturedMask) == gShot.wantMask) {
				gShot.pending = false;
				gShot.done = true;
			}
		}
	}

	// ---- C-ABI Method Implementations ---------------------------------------------------------------------------------------

	inline int ApiGetStatus(char* out, size_t cap) {
		UInt32 cellId = 0, worldId = 0, weatherId = 0, interior = 0, weaponOut = 0, firstPerson = 0;
		float px = 0, py = 0, pz = 0, rx = 0, rz = 0, hour = 0;
		float cx = 0, cy = 0, cz = 0;
		if (Player && Player->parentCell) {
			cellId = Player->parentCell->refID;
			TESWorldSpace* w = Player->GetWorldSpace();
			worldId = w ? w->refID : 0;
			interior = Player->parentCell->IsInterior() ? 1 : 0;
			px = Player->pos.x; py = Player->pos.y; pz = Player->pos.z;
			rx = Player->rot.x; rz = Player->rot.z;
			weaponOut = (Player->process && Player->process->IsWeaponOut()) ? 1 : 0;
			firstPerson = Player->IsFirstPerson() ? 1 : 0;
		}
		if (WorldSceneGraph && WorldSceneGraph->camera) {
			cx = WorldSceneGraph->camera->m_worldTransform.pos.x;
			cy = WorldSceneGraph->camera->m_worldTransform.pos.y;
			cz = WorldSceneGraph->camera->m_worldTransform.pos.z;
		}
		if (TheShaderManager) hour = TheShaderManager->ShaderConst.GameTime.y;
		if (Tes && Tes->sky && Tes->sky->firstWeather) weatherId = Tes->sky->firstWeather->refID;
		const double vaMb = ProcessVaUsedMb();
		const unsigned frame = TheFrameRateManager ? TheFrameRateManager->FrameNumber : 0u;
		const float fps = (TheFrameRateManager && TheFrameRateManager->ElapsedTime > 1e-4f) ? (1.0f / TheFrameRateManager->ElapsedTime) : 0.0f;
		const auto& gdw = GpuDrivenWorld::GetStats();
		const bool matDbg = TheShaderManager && TheShaderManager->Shaders.PBR && TheShaderManager->Shaders.PBR->MaterialRulesSettings.DebugView;

		const std::string commitEsc = EscJson(NVR_BUILD_COMMIT);
		char buf[1024];
		snprintf(buf, sizeof(buf),
			"{\"ok\":true,\"pid\":%lu,\"commit\":\"%s\",\"frame\":%u,\"fps\":%.1f,\"va_mb\":%.1f,"
			"\"cell\":\"%08X\",\"world\":\"%08X\",\"interior\":%s,"
			"\"player_pos\":[%.2f,%.2f,%.2f],\"player_rot\":[%.4f,%.4f],"
			"\"cam_pos\":[%.2f,%.2f,%.2f],\"hour\":%.3f,\"weather\":\"%08X\","
			"\"weapon_out\":%s,\"first_person\":%s,\"menu_open\":%s,\"mat_debug\":%s,"
			"\"gdw\":{\"active\":%s,\"claimed\":%u,\"fallback\":%u,\"begin_ms\":%.3f,\"render_ms\":%.3f,\"ring0\":%u}}",
			(unsigned long)GetCurrentProcessId(), commitEsc.c_str(), frame, SafeJsonFloat(fps), SafeJsonFloat(vaMb),
			cellId, worldId, interior ? "true" : "false",
			SafeJsonFloat(px), SafeJsonFloat(py), SafeJsonFloat(pz), SafeJsonFloat(rx), SafeJsonFloat(rz),
			SafeJsonFloat(cx), SafeJsonFloat(cy), SafeJsonFloat(cz), SafeJsonFloat(hour), weatherId,
			weaponOut ? "true" : "false", firstPerson ? "true" : "false",
			ImGuiManager::IsVisible() ? "true" : "false", matDbg ? "true" : "false",
			gdw.active ? "true" : "false", gdw.claimed, gdw.fallbackPasses,
			SafeJsonFloat(gdw.beginMs), SafeJsonFloat(gdw.renderMs), gdw.ring0Claimed);
		return CopyOut(buf, out, cap);
	}

	inline int ApiSetSetting(const char* section, const char* key, const char* value, char* out, size_t cap) {
		if (!TheSettingManager || !section || !key || !value) return CopyOut("{\"ok\":false,\"error\":\"missing args\"}", out, cap);
		SettingManager::Configuration::ConfigNode node;
		if (!TheSettingManager->Config.FillNode(&node, section, key)) {
			return CopyOut("{\"ok\":false,\"error\":\"setting not found\"}", out, cap);
		}
		switch (node.Type) {
		case SettingManager::Configuration::Boolean: {
			const bool b = (_stricmp(value, "true") == 0 || strcmp(value, "1") == 0 || _stricmp(value, "on") == 0);
			TheSettingManager->SetSetting(section, key, b);
			break;
		}
		case SettingManager::Configuration::Integer:
			TheSettingManager->SetSetting(section, key, atoi(value));
			break;
		case SettingManager::Configuration::String:
			TheSettingManager->SetSettingS(section, key, value);
			break;
		default:
			TheSettingManager->SetSetting(section, key, (float)atof(value));
			break;
		}
		TheSettingManager->LoadSettings();
		return CopyOut("{\"ok\":true}", out, cap);
	}

	inline int ApiSetEffect(const char* name, int enabled, char* out, size_t cap) {
		if (!TheSettingManager || !TheShaderManager || !name || !name[0]) return CopyOut("{\"ok\":false,\"error\":\"missing name\"}", out, cap);
		const bool want = (enabled != 0);
		if (TheSettingManager->GetMenuShaderEnabled(name) != want) {
			TheShaderManager->SwitchShaderStatus(name);
			TheSettingManager->LoadSettings();
		}
		return CopyOut("{\"ok\":true}", out, cap);
	}

	inline int ApiReloadShaders(char* out, size_t cap) {
		if (!TheShaderManager) return CopyOut("{\"ok\":false,\"error\":\"no ShaderManager\"}", out, cap);
		TheShaderManager->ShaderReloadQueued = true;
		TheShaderManager->EffectReloadQueued = true;
		return CopyOut("{\"ok\":true,\"queued\":true}", out, cap);
	}

	inline int ApiReloadMaterials(char* out, size_t cap) {
		MaterialEditorBridge::ReloadMaterialRulesFromDisk();
		return CopyOut("{\"ok\":true}", out, cap);
	}

	inline int ApiRequestShot(const char* outDir, const char* slug, uint32_t targetMask) {
		if (!outDir || !slug || !slug[0]) return -1;
		std::lock_guard<std::mutex> lk(gShot.mtx);
		gShot.pending = true;
		gShot.done = false;
		gShot.wantMask = targetMask ? targetMask : LiveStudio::kTargetFinal;
		gShot.capturedMask = 0u;
		gShot.captureFrame = 0u;
		gShot.outDir = outDir;
		gShot.slug = slug;
		gShot.files.clear();
		gShot.error.clear();
		return 0;
	}

	inline int ApiPollShot(char* out, size_t cap) {
		std::lock_guard<std::mutex> lk(gShot.mtx);
		if (!gShot.done) return 0; // still waiting
		std::string j = gShot.error.empty() ? "{\"ok\":true,\"done\":true,\"images\":{" : ("{\"ok\":false,\"done\":true,\"error\":\"" + EscJson(gShot.error) + "\",\"images\":{");
		bool first = true;
		for (const auto& kv : gShot.files) {
			if (!first) j += ',';
			first = false;
			j += "\"" + EscJson(kv.first) + "\":\"" + EscJson(kv.second) + "\"";
		}
		j += "}}";
		gShot.done = false;
		return CopyOut(j, out, cap);
	}

	inline int ApiQueryScene(float maxRadius, const char* filter, int onscreenOnly, int maxResults, char* out, size_t cap) {
		const auto objs = MaterialEditor::QuerySceneObjects(maxRadius, filter, onscreenOnly != 0, maxResults);
		const size_t limit = cap > 96u ? (cap - 96u) : 0u;
		bool truncated = false;
		std::string j = "{\"ok\":true,\"count\":";
		j += std::to_string(objs.size());
		j += ",\"objects\":[";
		for (size_t i = 0; i < objs.size(); ++i) {
			const auto& o = objs[i];
			char buf[256];
			snprintf(buf, sizeof(buf), "{\"ref\":\"%08X\",\"dist\":%.1f,\"radius\":%.1f,\"onscreen\":%s,"
				"\"pos\":[%.1f,%.1f,%.1f],\"rect\":[%.1f,%.1f,%.1f,%.1f],\"has_rmaos\":%s,",
				o.refFormId, SafeJsonFloat(o.dist), SafeJsonFloat(o.radius), o.onscreen ? "true" : "false",
				SafeJsonFloat(o.worldPos[0]), SafeJsonFloat(o.worldPos[1]), SafeJsonFloat(o.worldPos[2]),
				SafeJsonFloat(o.screenRect[0]), SafeJsonFloat(o.screenRect[1]), SafeJsonFloat(o.screenRect[2]), SafeJsonFloat(o.screenRect[3]),
				o.hasRmaos ? "true" : "false");
			std::string item(buf);
			item += "\"mesh\":\"" + EscJson(o.meshName) + "\",\"diffuse\":\"" + EscJson(o.normDiffuse) +
			        "\",\"mat\":\"" + EscJson(o.matClass) + "\",\"why\":\"" + EscJson(o.matWhy) + "\"}";
			if (j.size() + item.size() + 32u > limit) { truncated = true; break; }
			if (i) j += ',';
			j += item;
		}
		j += truncated ? "],\"truncated\":true}" : "],\"truncated\":false}";
		return CopyOut(j, out, cap);
	}

	inline int ApiFrameObject(const char* target, float dist, float yawDeg, float pitchDeg, char* out, size_t cap) {
		float pos[3] = {}, rot[2] = {};
		std::string matched;
		if (!MaterialEditor::ComputeFramePose(target, dist, yawDeg, pitchDeg, pos, rot, matched)) {
			return CopyOut("{\"ok\":false,\"error\":\"target not found in scene\"}", out, cap);
		}
		char nums[192];
		snprintf(nums, sizeof(nums), ",\"cam_pos\":[%.2f,%.2f,%.2f],\"cam_rot_deg\":[%.2f,%.2f]}",
			SafeJsonFloat(pos[0]), SafeJsonFloat(pos[1]), SafeJsonFloat(pos[2]),
			SafeJsonFloat(rot[0]), SafeJsonFloat(rot[1]));
		std::string j = "{\"ok\":true,\"matched\":\"" + EscJson(matched) + "\"";
		j += nums;
		return CopyOut(j, out, cap);
	}

	inline int ApiInspectPixel(int x, int y, char* out, size_t cap) {
		MaterialEditor::RaycastHit h;
		if (!MaterialEditor::RaycastScreen((float)x, (float)y, h) || !h.hit) {
			return CopyOut("{\"ok\":true,\"hit\":false}", out, cap);
		}
		char buf[384];
		snprintf(buf, sizeof(buf),
			"{\"ok\":true,\"hit\":true,\"ref\":\"%08X\",\"dist\":%.1f,"
			"\"hit_pos\":[%.2f,%.2f,%.2f],\"bound_center\":[%.2f,%.2f,%.2f],\"bound_radius\":%.2f,"
			"\"has_rmaos\":%s,\"has_spec\":%s,\"has_env\":%s,\"env_scale\":%.2f,\"gloss\":%.1f,",
			h.refFormId, h.dist,
			h.hitPos[0], h.hitPos[1], h.hitPos[2],
			h.boundCenter[0], h.boundCenter[1], h.boundCenter[2], h.boundRadius,
			h.hasRmaos ? "true" : "false", h.hasSpecular ? "true" : "false",
			h.hasEnvMap ? "true" : "false", h.envMapScale, h.glossiness);
		std::string j(buf);
		j += "\"mesh\":\"" + EscJson(h.meshName) + "\",\"real_mesh_name\":" + (h.hasRealMeshName ? "true" : "false") +
		     ",\"diffuse\":\"" + EscJson(h.normDiffuse) + "\",\"mat\":\"" + EscJson(h.ruleInfo.rule.Name) +
		     "\",\"why\":\"" + EscJson(h.ruleInfo.matchDesc) + "\"}";
		return CopyOut(j, out, cap);
	}

	inline int ApiTriggerRenderDoc(const char* pathTemplate, char* out, size_t cap) {
		GpuDebug::RenderDocApi112* api = GpuDebug::RenderDoc();
		if (!api) return CopyOut("{\"ok\":false,\"error\":\"renderdoc.dll not loaded\"}", out, cap);
		if (pathTemplate && pathTemplate[0] && api->SetCaptureFilePathTemplate) {
			using SetPathFn = void(__cdecl*)(const char*);
			reinterpret_cast<SetPathFn>(api->SetCaptureFilePathTemplate)(pathTemplate);
		}
		GpuDebug::RequestCapture(1, "LiveStudio");
		return CopyOut("{\"ok\":true,\"triggered\":true}", out, cap);
	}

	inline int ApiStartProfile(int frames) {
		std::lock_guard<std::mutex> lk(gProf.mtx);
		if (gProf.active) return -1;
		gProf.targetFrames = std::clamp(frames, 10, 600);
		gProf.framesSeen = 0;
		gProf.done = false;
		gProf.samples.clear();
		gProf.resultJson.clear();
		gProf.prevEnabled = GpuTimer::Enabled;
		gProf.prevProbe = GpuTimer::ProbeActive;
		gProf.prevOnSample = GpuTimer::OnSample;
		gProf.startMs = NowMs();
		GpuTimer::OnSample = &ProfileSampleCallback;
		GpuTimer::ProbeActive = true;
		GpuTimer::Enabled = true;
		gProf.active = true;
		return 0;
	}

	inline int ApiPollProfile(char* out, size_t cap) {
		std::lock_guard<std::mutex> lk(gProf.mtx);
		if (!gProf.done) return 0;
		gProf.done = false;
		return CopyOut(gProf.resultJson, out, cap);
	}

	inline int ApiCancelProfile() {
		std::lock_guard<std::mutex> lk(gProf.mtx);
		if (gProf.active) {
			GpuTimer::OnSample = gProf.prevOnSample;
			GpuTimer::Enabled = gProf.prevEnabled;
			GpuTimer::ProbeActive = gProf.prevProbe;
			gProf.active = false;
			gProf.done = false;
			gProf.samples.clear();
		}
		return 0;
	}

	inline int ApiGetUiTree(char* out, size_t cap) {
		ImGuiManager::StudioGetUiTreeJson(out, cap);
		return (out && cap) ? (int)strlen(out) : 0;
	}

	inline int ApiInjectText(const char* utf8) {
		ImGuiManager::StudioInjectText(utf8);
		return 0;
	}

	inline int ApiSetMenuOpen(int open, const char* page) {
		ImGuiManager::StudioSetOverlay(open != 0, page);
		return 0;
	}

	inline int ApiFeedMouse(float x, float y, int hasPos, int buttonMask, float wheelDelta, int active) {
		ImGuiManager::StudioFeedMouse(x, y, hasPos, buttonMask, wheelDelta, active);
		return 0;
	}

	inline int ApiFeedKey(int vk, int down) {
		ImGuiManager::StudioFeedKey(vk, down);
		return 0;
	}

	inline int ApiStartAnomalyWatch(int maxFrames, float spikeThresh, const char* outDir) {
		std::lock_guard<std::mutex> lk(gAnom.mtx);
		gAnom.active = true;
		gAnom.done = false;
		gAnom.triggered = false;
		gAnom.maxFrames = std::clamp(maxFrames, 10, 3600);
		gAnom.framesSeen = 0;
		gAnom.spikeThresh = std::clamp(spikeThresh, 0.01f, 0.5f);
		gAnom.outDir = outDir ? outDir : ".\\" VS_LOGS_FOLDER;
		gAnom.triggerReason.clear();
		gAnom.badImagePath.clear();
		gAnom.prevImagePath.clear();
		gAnom.prevBgra.clear();
		gAnom.prevW = gAnom.prevH = 0;
		gAnom.prevLuma = -1.0;
		return 0;
	}

	inline int ApiPollAnomalyWatch(char* out, size_t cap) {
		std::lock_guard<std::mutex> lk(gAnom.mtx);
		if (!gAnom.done) return 0;
		gAnom.done = false;
		char buf[256];
		snprintf(buf, sizeof(buf), "{\"ok\":true,\"done\":true,\"frames\":%d,\"triggered\":%s,\"worst_xy\":[%d,%d],",
			gAnom.framesSeen, gAnom.triggered ? "true" : "false", gAnom.worstTileX, gAnom.worstTileY);
		std::string j(buf);
		j += "\"reason\":\"" + EscJson(gAnom.triggerReason) + "\",\"bad_image\":\"" + EscJson(gAnom.badImagePath) +
		     "\",\"prev_image\":\"" + EscJson(gAnom.prevImagePath) + "\"}";
		return CopyOut(j, out, cap);
	}

	inline int ApiCancelAnomalyWatch() {
		std::lock_guard<std::mutex> lk(gAnom.mtx);
		gAnom.active = false;
		gAnom.done = false;
		gAnom.prevBgra.clear();
		return 0;
	}

	inline const LiveStudio::LiveStudioApi kApi = {
		LiveStudio::kAbiVersion,
		&ApiGetStatus,
		&ApiSetSetting,
		&ApiSetEffect,
		&ApiReloadShaders,
		&ApiReloadMaterials,
		&ApiRequestShot,
		&ApiPollShot,
		&ApiQueryScene,
		&ApiFrameObject,
		&ApiInspectPixel,
		&ApiTriggerRenderDoc,
		&ApiStartProfile,
		&ApiPollProfile,
		&ApiCancelProfile,
		&ApiGetUiTree,
		&ApiInjectText,
		&ApiSetMenuOpen,
		&ApiFeedMouse,
		&ApiFeedKey,
		&ApiStartAnomalyWatch,
		&ApiPollAnomalyWatch,
		&ApiCancelAnomalyWatch
	};

	inline bool HandleHandshake(void* data, uint32_t dataLen) {
		if (!data || dataLen != sizeof(LiveStudio::Handshake)) return false;
		auto* hs = (LiveStudio::Handshake*)data;
		if (hs->size != sizeof(LiveStudio::Handshake) || hs->abiVersion != LiveStudio::kAbiVersion) return false;
		hs->api = &kApi;
		Logger::Log("LIVE STUDIO: cross-DLL bridge bound (ABI v%u)", LiveStudio::kAbiVersion);
		return true;
	}

} // namespace LiveStudioBridge

#else

namespace LiveStudioBridge {
	inline void OnDeviceLost() {}
	inline void TickPreHud(IDirect3DDevice9*, IDirect3DSurface9*) {}
	inline void TickPostImGui(IDirect3DDevice9*) {}
	inline bool HandleHandshake(void*, uint32_t) { return false; }
}

#endif
