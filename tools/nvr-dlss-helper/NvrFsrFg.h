#pragma once
// UNOFFICIAL 2026-12-27: Standalone AMD FidelityFX FSR 3.1.4 Frame Generation (Vulkan) backend for NvrDlssHelper.exe.
// Dynamically loads MIT-licensed PrebuiltSignedDLL/amd_fidelityfx_vk.dll (FidelityFX SDK v1.1.4) so RTX 30/20, GTX,
// AMD Radeon, and Intel Arc GPUs get native engine-integrated 2x Frame Generation (with depth, motion vectors, HUDLess,
// post-ReShade, and our decoupled single-swapchain G-SYNC/FreeSync presenter) without needing FSR's own swapchain.

#include <windows.h>
#include <vulkan/vulkan.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "ffx_api/ffx_api.h"
#include "ffx_api/ffx_api_types.h"
#include "ffx_api/ffx_framegeneration.h"
#include "ffx_api/vk/ffx_api_vk.h"
#include "NvrDlssProtocol.h"

namespace NvrFsrFg {

	typedef void (*LogFn)(const char* fmt, ...);

	struct State {
		HMODULE					dll = nullptr;
		PfnFfxCreateContext		createContext = nullptr;
		PfnFfxDestroyContext	destroyContext = nullptr;
		PfnFfxConfigure			configure = nullptr;
		PfnFfxQuery				query = nullptr;
		PfnFfxDispatch			dispatch = nullptr;

		ffxContext				ctx = nullptr;
		uint32_t				ctxKey[6] = {}; // dispW, dispH, maxRenW, maxRenH, bbFmt, hlFmt
		uint32_t				hiRenW = 0;     // monotonic render-res high-water mark (avoids 4K scratch when RenderScale < 1)
		uint32_t				hiRenH = 0;
		uint64_t				frameId = 0;    // strictly monotonic (+1 per FSR FG dispatch)
		std::string				providerVersion;
		LogFn					logFn = nullptr;
		bool					loaded = false;
	};

	inline const char* ReturnCodeName(ffxReturnCode_t rc) {
		switch (rc) {
		case FFX_API_RETURN_OK:                     return "OK";
		case FFX_API_RETURN_ERROR:                  return "ERROR";
		case FFX_API_RETURN_ERROR_UNKNOWN_DESCTYPE: return "UNKNOWN_DESCTYPE";
		case FFX_API_RETURN_ERROR_RUNTIME_ERROR:    return "RUNTIME_ERROR";
		case FFX_API_RETURN_NO_PROVIDER:            return "NO_PROVIDER";
		case FFX_API_RETURN_ERROR_MEMORY:           return "ERROR_MEMORY";
		case FFX_API_RETURN_ERROR_PARAMETER:        return "ERROR_PARAMETER";
		default:                                    return "UNKNOWN";
		}
	}

	inline bool Init(State& s, const std::wstring& exeDir, LogFn logFn, std::string& outWhy) {
		s.logFn = logFn;
		if (s.loaded) return true;
		const std::wstring dllPath = exeDir + L"\\amd_fidelityfx_vk.dll";
		if (GetFileAttributesW(dllPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
			outWhy = "amd_fidelityfx_vk.dll not found next to NvrDlssHelper.exe";
			return false;
		}
		s.dll = LoadLibraryW(dllPath.c_str());
		if (!s.dll) {
			char buf[96];
			snprintf(buf, sizeof(buf), "LoadLibrary(amd_fidelityfx_vk.dll) failed (Win32 error %lu)", GetLastError());
			outWhy = buf;
			return false;
		}
		s.createContext  = reinterpret_cast<PfnFfxCreateContext>(GetProcAddress(s.dll, "ffxCreateContext"));
		s.destroyContext = reinterpret_cast<PfnFfxDestroyContext>(GetProcAddress(s.dll, "ffxDestroyContext"));
		s.configure      = reinterpret_cast<PfnFfxConfigure>(GetProcAddress(s.dll, "ffxConfigure"));
		s.query          = reinterpret_cast<PfnFfxQuery>(GetProcAddress(s.dll, "ffxQuery"));
		s.dispatch       = reinterpret_cast<PfnFfxDispatch>(GetProcAddress(s.dll, "ffxDispatch"));
		if (!s.createContext || !s.destroyContext || !s.configure || !s.dispatch) {
			FreeLibrary(s.dll);
			s.dll = nullptr;
			outWhy = "amd_fidelityfx_vk.dll missing required ffx* C API exports";
			return false;
		}
		s.loaded = true;
		return true;
	}

	inline void DestroyContext(State& s, VkDevice device) {
		if (s.ctx && s.destroyContext) {
			if (device != VK_NULL_HANDLE) vkDeviceWaitIdle(device);
			s.destroyContext(&s.ctx, nullptr);
			s.ctx = nullptr;
		}
		memset(s.ctxKey, 0, sizeof(s.ctxKey));
		s.hiRenW = 0;
		s.hiRenH = 0;
		s.frameId = 0;
	}

	inline void Shutdown(State& s, VkDevice device) {
		DestroyContext(s, device);
		if (s.dll) {
			FreeLibrary(s.dll);
			s.dll = nullptr;
		}
		s.createContext = nullptr;
		s.destroyContext = nullptr;
		s.configure = nullptr;
		s.query = nullptr;
		s.dispatch = nullptr;
		s.loaded = false;
	}

	inline VkInstance g_vkInstance = VK_NULL_HANDLE;
	inline LogFn g_procLogFn = nullptr;

	inline PFN_vkVoidFunction VKAPI_CALL FfxDeviceProcAddr(VkDevice dev, const char* name) {
		if (!name) return nullptr;
		PFN_vkVoidFunction fn = vkGetDeviceProcAddr(dev, name);
		if (fn) return fn;
		// Vulkan 1.1/1.2 promoted KHR aliases (e.g. vkGetBufferMemoryRequirements2KHR -> vkGetBufferMemoryRequirements2)
		const size_t len = strlen(name);
		if (len > 3 && strcmp(name + len - 3, "KHR") == 0) {
			std::string coreName(name, len - 3);
			fn = vkGetDeviceProcAddr(dev, coreName.c_str());
			if (fn) return fn;
		}
		if (g_vkInstance != VK_NULL_HANDLE) {
			fn = vkGetInstanceProcAddr(g_vkInstance, name);
			if (fn) return fn;
		}
		return nullptr;
	}

	inline bool EnsureContext(State& s, VkInstance instance, VkDevice device, VkPhysicalDevice physical,
		uint32_t dispW, uint32_t dispH, uint32_t maxRenW, uint32_t maxRenH,
		VkFormat bbFmt, VkFormat hlFmt, std::string& outWhy)
	{
		if (!s.loaded || !device || !physical || !dispW || !dispH) {
			outWhy = "FSR 3.1 FG not loaded or invalid device/size";
			return false;
		}
		g_vkInstance = instance;
		g_procLogFn = s.logFn;
		if (!maxRenW) maxRenW = dispW;
		if (!maxRenH) maxRenH = dispH;
		if (hlFmt == VK_FORMAT_UNDEFINED) hlFmt = bbFmt;

		const uint32_t ffxBbFmt = ffxApiGetSurfaceFormatVK(bbFmt);
		const uint32_t ffxHlFmt = ffxApiGetSurfaceFormatVK(hlFmt);
		if (ffxBbFmt == FFX_API_SURFACE_FORMAT_UNKNOWN) {
			char buf[96];
			snprintf(buf, sizeof(buf), "unsupported backbuffer VkFormat %u", (unsigned)bbFmt);
			outWhy = buf;
			return false;
		}
		const uint32_t key[6] = { dispW, dispH, maxRenW, maxRenH, ffxBbFmt, ffxHlFmt };
		if (s.ctx && memcmp(key, s.ctxKey, sizeof(key)) == 0) return true;

		DestroyContext(s, device);
		// Preserve high-water render size across context recreation so RenderScale dips never thrash contexts.
		s.hiRenW = maxRenW;
		s.hiRenH = maxRenH;

		ffxCreateBackendVKDesc backendDesc = {};
		backendDesc.header.type      = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
		backendDesc.header.pNext     = nullptr;
		backendDesc.vkDevice         = device;
		backendDesc.vkPhysicalDevice = physical;
		backendDesc.vkDeviceProcAddr = FfxDeviceProcAddr;

		ffxCreateContextDescFrameGenerationHudless hlDesc = {};
		hlDesc.header.type             = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_HUDLESS;
		hlDesc.header.pNext            = &backendDesc.header;
		hlDesc.hudlessBackBufferFormat = (ffxHlFmt != FFX_API_SURFACE_FORMAT_UNKNOWN) ? ffxHlFmt : ffxBbFmt;

		ffxCreateContextDescFrameGeneration fgDesc = {};
		fgDesc.header.type          = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
		fgDesc.header.pNext         = &hlDesc.header;
		// NVR_DLSS_IMAGE_DEPTH is always standard non-inverted [0..1] finite depth; MVs are render-res unjittered.
		fgDesc.flags                = 0u;
		fgDesc.displaySize.width    = dispW;
		fgDesc.displaySize.height   = dispH;
		fgDesc.maxRenderSize.width  = maxRenW;
		fgDesc.maxRenderSize.height = maxRenH;
		fgDesc.backBufferFormat     = ffxBbFmt;

		const ffxReturnCode_t rc = s.createContext(&s.ctx, &fgDesc.header, nullptr);
		if (rc != FFX_API_RETURN_OK || !s.ctx) {
			char buf[160];
			snprintf(buf, sizeof(buf), "ffxCreateContext(FSR FG %ux%u, render %ux%u, fmt %u) failed: %s (%u)",
				dispW, dispH, maxRenW, maxRenH, (unsigned)bbFmt, ReturnCodeName(rc), (unsigned)rc);
			outWhy = buf;
			s.ctx = nullptr;
			return false;
		}
		memcpy(s.ctxKey, key, sizeof(key));
		s.frameId = 0;

		if (s.query) {
			ffxQueryGetProviderVersion ver = {};
			ver.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
			if (s.query(&s.ctx, &ver.header) == FFX_API_RETURN_OK && ver.versionName) {
				s.providerVersion = ver.versionName;
			}
		}
		if (s.logFn) {
			s.logFn("FSR 3.1 FG: FidelityFX Vulkan context created (%ux%u, maxRender %ux%u, fmt %u, provider=%s)",
				dispW, dispH, maxRenW, maxRenH, (unsigned)bbFmt,
				s.providerVersion.empty() ? "unknown" : s.providerVersion.c_str());
		}
		return true;
	}

	inline FfxApiResource MakeImageResource(VkImage img, VkFormat fmt, uint32_t w, uint32_t h,
		VkImageUsageFlags usage, uint32_t state)
	{
		if (img == VK_NULL_HANDLE || !w || !h) {
			FfxApiResource empty = {};
			return empty;
		}
		VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
		ci.imageType   = VK_IMAGE_TYPE_2D;
		ci.format      = fmt;
		ci.extent      = { w, h, 1 };
		ci.mipLevels   = 1;
		ci.arrayLayers = 1;
		ci.usage       = usage;
		const FfxApiResourceDescription desc = ffxApiGetImageResourceDescriptionVK(img, ci, 0u);
		return ffxApiGetResourceVK(reinterpret_cast<void*>(img), desc, state);
	}

	inline bool Record(State& s, VkInstance instance, VkDevice device, VkPhysicalDevice physical, VkCommandBuffer cmd,
		VkImage bbImg, VkFormat bbFmt, uint32_t bbW, uint32_t bbH,
		VkImage hlImg, VkFormat hlFmt, uint32_t hlW, uint32_t hlH, bool useHudless,
		VkImage depthImg, VkFormat depthFmt, uint32_t depthW, uint32_t depthH,
		VkImage mvImg, VkFormat mvFmt, uint32_t mvTexW, uint32_t mvTexH,
		VkImage outImg, VkFormat outFmt,
		uint32_t activeMvW, uint32_t activeMvH,
		const NvrDlssFgParams& fp, float frameTimeMs, bool forceReset, bool& outDidReset, std::string& outWhy)
	{
		outDidReset = true;
		const uint32_t rawRenW = activeMvW ? activeMvW : (depthW ? depthW : bbW);
		const uint32_t rawRenH = activeMvH ? activeMvH : (depthH ? depthH : bbH);
		const uint32_t renW = (rawRenW <= bbW) ? rawRenW : bbW;
		const uint32_t renH = (rawRenH <= bbH) ? rawRenH : bbH;
		// Size FSR internal optical-flow/dilation surfaces to actual render res (2.25x smaller at RenderScale 0.67);
		// grow monotonically if RenderScale increases so context recreation never thrashes.
		if (renW > s.hiRenW) s.hiRenW = renW;
		if (renH > s.hiRenH) s.hiRenH = renH;
		const uint32_t maxRenW = s.hiRenW ? s.hiRenW : renW;
		const uint32_t maxRenH = s.hiRenH ? s.hiRenH : renH;
		if (!EnsureContext(s, instance, device, physical, bbW, bbH, maxRenW, maxRenH, bbFmt, useHudless ? hlFmt : bbFmt, outWhy))
			return false;

		const uint64_t fid = ++s.frameId;
		const bool reset = forceReset || (fp.reset != 0) || (fid == 1);
		outDidReset = reset;

		const VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
		{
			VkImageMemoryBarrier pre[5] = {};
			uint32_t n = 0;
			auto addPre = [&](VkImage img, VkAccessFlags dstAcc) {
				VkImageMemoryBarrier& b = pre[n++];
				b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
				b.srcAccessMask = 0;
				b.dstAccessMask = dstAcc;
				b.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
				b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
				b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
				b.image = img;
				b.subresourceRange = range;
			};
			addPre(bbImg, VK_ACCESS_SHADER_READ_BIT);
			if (useHudless && hlImg != VK_NULL_HANDLE) addPre(hlImg, VK_ACCESS_SHADER_READ_BIT);
			addPre(depthImg, VK_ACCESS_SHADER_READ_BIT);
			addPre(mvImg, VK_ACCESS_SHADER_READ_BIT);
			addPre(outImg, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
			vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
				0, 0, nullptr, 0, nullptr, n, pre);
		}

		const VkImageUsageFlags roUsage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
		const VkImageUsageFlags rwUsage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;

		const FfxApiResource rBB    = MakeImageResource(bbImg, bbFmt, bbW, bbH, roUsage, FFX_API_RESOURCE_STATE_COMMON);
		const FfxApiResource rHL    = (useHudless && hlImg != VK_NULL_HANDLE)
			? MakeImageResource(hlImg, hlFmt, hlW, hlH, roUsage, FFX_API_RESOURCE_STATE_COMMON)
			: FfxApiResource{};
		const FfxApiResource rDepth = MakeImageResource(depthImg, depthFmt, depthW, depthH, roUsage, FFX_API_RESOURCE_STATE_COMMON);
		const FfxApiResource rMV    = MakeImageResource(mvImg, mvFmt, mvTexW, mvTexH, roUsage, FFX_API_RESOURCE_STATE_COMMON);
		const FfxApiResource rOut   = MakeImageResource(outImg, outFmt, bbW, bbH, rwUsage, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);

		// 1. Configure standalone mode (NO_SWAPCHAIN_CONTEXT_NOTIFY -> never touches an FSR swapchain).
		ffxConfigureDescFrameGeneration cfg = {};
		cfg.header.type            = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
		cfg.header.pNext           = nullptr;
		cfg.swapChain              = nullptr;
		cfg.frameGenerationEnabled = true;
		cfg.allowAsyncWorkloads    = false;
		cfg.HUDLessColor           = rHL;
		cfg.flags                  = FFX_FRAMEGENERATION_FLAG_NO_SWAPCHAIN_CONTEXT_NOTIFY;
		cfg.onlyPresentGenerated   = false;
		cfg.generationRect         = { 0, 0, (int32_t)bbW, (int32_t)bbH };
		cfg.frameID                = fid;
		ffxReturnCode_t rc = s.configure(&s.ctx, &cfg.header);
		if (rc != FFX_API_RETURN_OK) {
			char buf[128];
			snprintf(buf, sizeof(buf), "ffxConfigure(FG) failed: %s (%u)", ReturnCodeName(rc), (unsigned)rc);
			outWhy = buf;
			return false;
		}

		// 2. Dispatch Prepare + CameraInfo (FSR 3.1.4 high-quality motion/depth dilation).
		ffxDispatchDescFrameGenerationPrepareCameraInfo camInfo = {};
		camInfo.header.type  = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_CAMERAINFO;
		camInfo.header.pNext = nullptr;
		for (int i = 0; i < 3; ++i) {
			camInfo.cameraPosition[i] = fp.cameraPos[i];
			camInfo.cameraUp[i]       = fp.cameraUp[i];
			camInfo.cameraRight[i]    = fp.cameraRight[i];
			camInfo.cameraForward[i]  = fp.cameraFwd[i];
		}

		ffxDispatchDescFrameGenerationPrepare prep = {};
		prep.header.type             = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE;
		prep.header.pNext            = &camInfo.header;
		prep.frameID                 = fid;
		prep.flags                   = FFX_FRAMEGENERATION_FLAG_NO_SWAPCHAIN_CONTEXT_NOTIFY;
		prep.commandList             = reinterpret_cast<void*>(cmd);
		prep.renderSize              = { renW, renH };
		prep.jitterOffset            = { fp.jitterX, fp.jitterY };
		// NVR_DLSS_IMAGE_MOTION stores UV-space deltas (prevUV - curUV). ffxFrameInterpolationPrepare divides
		// motionVectorScale by renderSize, so passing (renW, renH) yields exact UV-space scale 1.0 (matches UpscalerFsr31.cpp).
		prep.motionVectorScale       = { (float)renW, (float)renH };
		prep.frameTimeDelta          = (frameTimeMs > 0.5f && frameTimeMs < 250.0f) ? frameTimeMs : 16.67f;
		prep.unused_reset            = reset;
		prep.cameraNear              = (fp.cameraNear > 0.0f) ? fp.cameraNear : 5.0f;
		prep.cameraFar               = (fp.cameraFar > prep.cameraNear) ? fp.cameraFar : 100000.0f;
		prep.cameraFovAngleVertical  = (fp.cameraFov > 0.0f) ? fp.cameraFov : 1.22173f;
		prep.viewSpaceToMetersFactor = 1.0f / 70.0f; // FNV: 70 game units = 1 metre
		prep.depth                   = rDepth;
		prep.motionVectors           = rMV;
		rc = s.dispatch(&s.ctx, &prep.header);
		if (rc != FFX_API_RETURN_OK) {
			char buf[128];
			snprintf(buf, sizeof(buf), "ffxDispatch(FG Prepare) failed: %s (%u)", ReturnCodeName(rc), (unsigned)rc);
			outWhy = buf;
			return false;
		}

		// 3. Dispatch Optical Flow + Frame Interpolation into outImg (h.fgOutputs[0]).
		ffxDispatchDescFrameGeneration disp = {};
		disp.header.type                = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION;
		disp.header.pNext               = nullptr;
		disp.commandList                = reinterpret_cast<void*>(cmd);
		disp.presentColor               = rBB;
		disp.outputs[0]                 = rOut;
		disp.numGeneratedFrames         = 1u;
		disp.reset                      = reset;
		disp.backbufferTransferFunction = fp.colorBuffersHdr
			? FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SCRGB
			: FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SRGB;
		disp.minMaxLuminance[0]         = 0.0f;
		disp.minMaxLuminance[1]         = 1000.0f;
		disp.generationRect             = { 0, 0, (int32_t)bbW, (int32_t)bbH };
		disp.frameID                    = fid;
		rc = s.dispatch(&s.ctx, &disp.header);
		if (rc != FFX_API_RETURN_OK) {
			char buf[128];
			snprintf(buf, sizeof(buf), "ffxDispatch(FG Interpolate) failed: %s (%u)", ReturnCodeName(rc), (unsigned)rc);
			outWhy = buf;
			return false;
		}

		// Ensure compute writes to outImg are visible to subsequent bundle copy / D3D9 CopyFromShared.
		VkImageMemoryBarrier post = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
		post.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
		post.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_MEMORY_READ_BIT;
		post.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
		post.newLayout = VK_IMAGE_LAYOUT_GENERAL;
		post.srcQueueFamilyIndex = post.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		post.image = outImg;
		post.subresourceRange = range;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
			0, 0, nullptr, 0, nullptr, 1, &post);
		return true;
	}

} // namespace NvrFsrFg
