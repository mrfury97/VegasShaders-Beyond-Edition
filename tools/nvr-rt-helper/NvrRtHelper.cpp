// NvrRtHelper.exe -- the 64-bit helper that owns New Vegas Reloaded's ray tracing scene. MIT licence (LICENSE here).
//
// Why a separate process: Fallout New Vegas, NVR and the NVR DXVK d3d9.dll are 32-bit, and Windows' 32-bit Vulkan drivers
// offer no ray tracing (AMD 25.10 / NVIDIA 582 measured 2026-10-28). This helper makes its own Vulkan 1.2 device on the GPU
// the game uses (matched by LUID), imports the images and the two timeline semaphores the fork exports (patch 0026), keeps
// the bottom-level structures of every geometry NVR sends through the arena image (fork patch 0028, StageGeometry), rebuilds
// the scene (top level) from NVR's instance list every frame and runs NVR's trace passes (compute shaders with
// GL_EXT_ray_query) between a GPU wait for "inputs ready" = N and a signal of "output ready" = N. Protocol: NvrRtProtocol.h;
// design and the pass rules: docs/next/FORK-RT-CORE.md in the NVR repository.
//
// Usage:
//   NvrRtHelper.exe --shm <name> [--log <file name>]   started by NVR (never by hand); --log: another log name next to the exe
//                                  (2026-11-07 rt-shutdown: the RT test host's second helper). Every exit signals each published
//                                  frame's "output ready" and waits for the GPU first: ShutdownDrain.
//   NvrRtHelper.exe --probe       prints every GPU and whether it can run the helper, then exits
//   NvrRtHelper.exe --replay <capture.nvrcap> [--shader <name>=<file.spv> ...] [--shaders <folder>] [--runs N] [--out <folder>]
//                                  UNOFFICIAL 2026-11-03: runs one captured frame again without the game (docs/next/RT-REPLAY.md).
//                                  A capture is written when NvrRtHelper.capture (checked every 60 frames) or NvrRtHelper.capture-at
//                                  (read at start) is next to the exe: CaptureSpec below.
//
// The pass binding layout (set 0), the same for every trace shader:
//   binding 0      accelerationStructureEXT     the scene
//   binding 1      uniform block (std140)        the pass's constants (NvrRtPass::constants, up to 512 bytes)
//   binding 2 + i  image2D (storage, GENERAL)    the pass's images[i] (declare the format, e.g. r32f, rgba16f, r16f)
//   binding 10     readonly SSBO                 NvrRtInstanceRecord per instance (albedo, flags, where its triangles are)
//   binding 11     readonly SSBO                 uint words: every geometry's float3 positions and uint triangle list

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#define VK_USE_PLATFORM_WIN32_KHR
#include <vulkan/vulkan.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstddef>
#include <cmath>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <chrono>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "NvrRtProtocol.h"
#include "NvrAssetProtocol.h"
#include "NvrRtCapture.h"	// UNOFFICIAL 2026-11-03 frame capture / replay (claude/rt-replay)
#include "RtArenaGuard.h"	// kRtArenaGuardSpv (RtArenaGuard.comp)
#include "RtNormals.h"	// kRtNormalsSpv (RtNormals.comp): smooth vertex normals (2026-11-07 perf-reflfix)
#include "RtDisplace.h"		// kRtDisplaceSpv (RtDisplace.comp; UNOFFICIAL 2026-11-07, protocol 8: NvrRtDisplace.inl)
#include "RtOmm.h"			// kRtOmmSpv (RtOmm.comp; UNOFFICIAL 2026-11-07 ptaaa-omm, protocol 9: NvrRtOmm.inl)
#include "RtOmmProbe.h"		// kRtOmmProbeSpv (RtOmmProbe.comp: the opacity micromaps' hardware self-test)
#include "NvrRtOmmMath.h"	// the micromaps' curve, thresholds, levels (shared with the RT test host)

namespace {

	// ---------------------------------------------------------------------------------------------------------------------
	// Log: NvrRtHelper.log next to the exe (or in the temp folder), plus the last status line into the shared block.

	CRITICAL_SECTION	g_logLock;
	FILE*				g_log = nullptr;
	NvrRtShared*		g_shared = nullptr;
	bool g_cpuWait = false, g_highPriority = false, g_measure = false, g_calibratedExt = false;	// (2026-11-10) --wait cpu, --gpu-priority high, --measure (described at WaitSlot)
	HANDLE g_parent = nullptr;
	bool g_cpuSignal = false;	// (2026-11-10 --signal cpu) see RecordFrame's submit
	int g_timerResult = -2;	// (--timer-1ms) -2 not asked, 0 set, else refused
	HANDLE				g_statusEvent = nullptr;
	bool				g_console = false;
	std::wstring		g_exeDir;
	// 2026-11-17 (security review 2): the files that switch developer tools on when dropped next to the exe (NvrRtHelper.capture,
	// NvrRtHelper.capture-at, NvrRtHelper.validate) count only when the helper was started with --dev, which the game DLL passes
	// only from a development build (NVR_TEST_TOOLS; RtCore.cpp). The helper's folder is one a mod archive can put files in, and a
	// capture file there wrote hundreds of MB per frame at every start of a player's game. (Not an environment variable: the
	// fork's dxvk.conf option nvr.debugEnv can set those from a file.)
	bool g_dev = false;
	bool DevSwitches() { return g_dev; }
	// UNOFFICIAL 2026-11-09 (players: "shader compiling takes up to 5 minutes" since 1.0.6; docs/next/RT-PT-REVIEW-2026-11-09.md 9.2) the trace
	// pipelines' cache on disk. Every pipeline was built from its SPIR-V at every start (44 .spv now, 22 in 1.0.5; 55 s measured on an
	// integrated GPU, and the game waits up to 300 s for "ready"): ray tracing was simply absent for that long after every launch. The
	// driver's compiled pipelines are now kept in NvrRtPipelines.cache next to the helper (written after the first "ready" and whenever a
	// pipeline is built later) and handed back at the next start; the driver checks them against the GPU and its own version (the header is
	// checked here too), so another card or a driver update just rebuilds once. A file named NvrRtPipelines.off next to the helper: no
	// cache, exactly as before. VK_NULL_HANDLE (no cache) is what every pipeline was made with until now.
	VkPipelineCache		g_pipelineCache = VK_NULL_HANDLE;
	size_t				g_pipelineCacheSaved = 0;	// the size last written (0: nothing yet)
	bool				g_pipelineCacheLive = false;	// after the first save: a pipeline built later is saved at once
	bool				g_serialPipelines = false;	// (2026-11-11) --serial-pipelines: the start's pipelines one after another (see the start block)

	void Log(const char* format, ...) {
		char line[1024];
		va_list args;
		va_start(args, format);
		vsnprintf(line, sizeof(line), format, args);
		va_end(args);
		SYSTEMTIME t;
		GetLocalTime(&t);
		EnterCriticalSection(&g_logLock);
		if (g_log) {
			fprintf(g_log, "%02u:%02u:%02u.%03u %s\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, line);
			fflush(g_log);
		}
		if (g_console) printf("%s\n", line);
		LeaveCriticalSection(&g_logLock);
	}

	void Status(const char* format, ...) {
		char line[512];
		va_list args;
		va_start(args, format);
		vsnprintf(line, sizeof(line), format, args);
		va_end(args);
		Log("%s", line);
		if (g_shared) {
			strncpy_s(g_shared->message, sizeof(g_shared->message), line, _TRUNCATE);
			MemoryBarrier();
			InterlockedIncrement((volatile LONG*)&g_shared->messageSerial);
			if (g_statusEvent) SetEvent(g_statusEvent);
		}
	}

	void SetState(NvrRtState state) {
		if (!g_shared) return;
		MemoryBarrier();
		g_shared->state = state;
		if (g_statusEvent) SetEvent(g_statusEvent);
	}

	std::wstring ExeDir() {
		wchar_t path[MAX_PATH] = {};
		GetModuleFileNameW(nullptr, path, MAX_PATH);
		std::wstring dir(path);
		size_t slash = dir.find_last_of(L"\\/");
		return slash == std::wstring::npos ? L"." : dir.substr(0, slash);
	}

	void OpenLog(const wchar_t* name) {
		std::wstring path = g_exeDir + L"\\" + name;
		if (_wfopen_s(&g_log, path.c_str(), L"w") != 0) {
			wchar_t temp[MAX_PATH] = {};
			GetTempPathW(MAX_PATH, temp);
			path = std::wstring(temp) + name;
			if (_wfopen_s(&g_log, path.c_str(), L"w") != 0) g_log = nullptr;
		}
	}

	const char* VkResultName(VkResult r) {
		switch (r) {
			case VK_SUCCESS: return "VK_SUCCESS";
			case VK_TIMEOUT: return "VK_TIMEOUT";
			case VK_NOT_READY: return "VK_NOT_READY";
			case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
			case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
			case VK_ERROR_INITIALIZATION_FAILED: return "VK_ERROR_INITIALIZATION_FAILED";
			case VK_ERROR_DEVICE_LOST: return "VK_ERROR_DEVICE_LOST";
			case VK_ERROR_EXTENSION_NOT_PRESENT: return "VK_ERROR_EXTENSION_NOT_PRESENT";
			case VK_ERROR_FEATURE_NOT_PRESENT: return "VK_ERROR_FEATURE_NOT_PRESENT";
			case VK_ERROR_INVALID_EXTERNAL_HANDLE: return "VK_ERROR_INVALID_EXTERNAL_HANDLE";
			case VK_ERROR_INVALID_SHADER_NV: return "VK_ERROR_INVALID_SHADER_NV";
			default: return "VkResult(other)";
		}
	}

#define VK_CHECK(call, what) do { VkResult r_ = (call); if (r_ != VK_SUCCESS) { Status("Vulkan: %s failed: %s (%d)", what, VkResultName(r_), (int)r_); return false; } } while (0)

	bool HasExtension(const std::vector<VkExtensionProperties>& list, const char* name) {
		for (const VkExtensionProperties& e : list) if (!strcmp(e.extensionName, name)) return true;
		return false;
	}

	VkDeviceSize AlignUp(VkDeviceSize v, VkDeviceSize a) { return (v + a - 1) / a * a; }

	const uint32_t kCmdRing = 4;
	const uint32_t kQueriesPerSlot = 4 + NVR_RT_MAX_PASSES;	// start, after the builds, after the scene, end; then one after each pass
	const uint32_t kCompactPerSlot = 512;	// compacted-size queries a frame (more new static geometries wait for a later rebuild: none)
	const VkDeviceSize kPoolBlock = 64ull << 20;
	const uint32_t kDataWords = 32u << 20;	// the geometry data (binding 11): 128 MB of positions and indices

	// ---------------------------------------------------------------------------------------------------------------------
	// The device: the GPU NVR's DXVK uses, with ray queries, acceleration structures, buffer addresses, timeline semaphores and
	// Win32 external memory / semaphores.

	struct VulkanDevice {
		VkInstance			instance = VK_NULL_HANDLE;
		VkPhysicalDevice	physical = VK_NULL_HANDLE;
		VkDevice			device = VK_NULL_HANDLE;
		uint32_t			queueFamily = 0;
		VkQueue				queue = VK_NULL_HANDLE;
		VkPhysicalDeviceProperties	properties = {};
		VkPhysicalDeviceIDProperties ids = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES };
		VkPhysicalDeviceAccelerationStructurePropertiesKHR asProperties = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR };
		VkPhysicalDeviceMemoryProperties memory = {};
		uint32_t			timestampBits = 0;
		const char*			matchedBy = "";
		bool				bindless = false;		// (2026-11-07, protocol 7) descriptor indexing: real textures (NvrRtTextures.inl)
		bool				partiallyBound = false;
		bool				hasRt = false;
		bool				hasBda = false;
		bool				hasMemoryBudget = false;
		bool				hasMemoryPriority = false;
		bool				hasPageableMemory = false;
		float				anisotropy = 1.0f;		// samplerAnisotropy: the device's max, 1 = off	// how the game's GPU was found: "adapter LUID" / "device UUID" / "first RT GPU (probe)"
		PFN_vkImportSemaphoreWin32HandleKHR			importSemaphoreWin32Handle = nullptr;
		PFN_vkCreateAccelerationStructureKHR		createAs = nullptr;
		PFN_vkDestroyAccelerationStructureKHR		destroyAs = nullptr;
		PFN_vkGetAccelerationStructureBuildSizesKHR	buildSizes = nullptr;
		PFN_vkGetAccelerationStructureDeviceAddressKHR asAddress = nullptr;
		PFN_vkCmdBuildAccelerationStructuresKHR		cmdBuildAs = nullptr;
		PFN_vkCmdWriteAccelerationStructuresPropertiesKHR cmdWriteAsProperties = nullptr;	// compaction (2026-10-30)
		PFN_vkCmdCopyAccelerationStructureKHR		cmdCopyAs = nullptr;
		// UNOFFICIAL 2026-11-07 (ptaaa-omm, protocol 9) VK_EXT_opacity_micromap, optional (NvrRtOmm.inl): enabled where the device has it
		bool				omm = false;
		uint32_t			ommMaxLevel = 0;		// maxOpacity4StateSubdivisionLevel
		PFN_vkCreateMicromapEXT			createMicromap = nullptr;
		PFN_vkDestroyMicromapEXT		destroyMicromap = nullptr;
		PFN_vkCmdBuildMicromapsEXT		cmdBuildMicromaps = nullptr;
		PFN_vkGetMicromapBuildSizesEXT	micromapBuildSizes = nullptr;
	};

	// Whether a physical device can run the helper; why not in `why`.
	bool DeviceUsable(VkPhysicalDevice d, std::string& why, bool requireRt = true) {
		uint32_t count = 0;
		vkEnumerateDeviceExtensionProperties(d, nullptr, &count, nullptr);
		std::vector<VkExtensionProperties> exts(count);
		vkEnumerateDeviceExtensionProperties(d, nullptr, &count, exts.data());
		const char* baseRequired[] = {
			VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME,
			VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME
		};
		for (const char* name : baseRequired)
			if (!HasExtension(exts, name)) { why = std::string("no ") + name; return false; }
		if (requireRt) {
			const char* rtRequired[] = {
				VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
				VK_KHR_RAY_QUERY_EXTENSION_NAME,
				VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME
			};
			for (const char* name : rtRequired)
				if (!HasExtension(exts, name)) { why = std::string("no ") + name; return false; }
		}
		VkPhysicalDeviceRayQueryFeaturesKHR rq = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR };
		VkPhysicalDeviceAccelerationStructureFeaturesKHR as = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR, &rq };
		VkPhysicalDeviceVulkan12Features f12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, requireRt ? (void*)&as : nullptr };
		VkPhysicalDeviceFeatures2 f = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f12 };
		vkGetPhysicalDeviceFeatures2(d, &f);
		if (!f12.timelineSemaphore) { why = "no timeline semaphores"; return false; }
		if (requireRt) {
			if (!rq.rayQuery) { why = "rayQuery feature off"; return false; }
			if (!as.accelerationStructure) { why = "accelerationStructure feature off"; return false; }
			if (!f12.bufferDeviceAddress) { why = "no bufferDeviceAddress"; return false; }
		}
		return true;
	}

	// luid / uuid: the game's GPU; null: the first usable one (probe).
	bool CreateVulkanDevice(VulkanDevice& vk, const uint8_t* luid, bool luidValid, const uint8_t* uuid, bool requireRt = true) {
		uint32_t loaderVersion = VK_API_VERSION_1_0;
		PFN_vkEnumerateInstanceVersion enumerateVersion = (PFN_vkEnumerateInstanceVersion)vkGetInstanceProcAddr(nullptr, "vkEnumerateInstanceVersion");
		if (enumerateVersion) enumerateVersion(&loaderVersion);
		if (loaderVersion < VK_API_VERSION_1_2) { Status("Vulkan: the loader is older than 1.2"); return false; }

		VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
		app.pApplicationName = "NvrRtHelper";
		app.applicationVersion = 1;
		app.pEngineName = "New Vegas Reloaded";
		app.engineVersion = 1;
		app.apiVersion = VK_API_VERSION_1_2;
		VkInstanceCreateInfo instanceInfo = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
		instanceInfo.pApplicationInfo = &app;
		// (2026-11-06, NVIDIA device-lost hunt) dev switch: a file NvrRtHelper.validate next to the exe turns on the Khronos validation
		// layer for this process only (the loader's VK_LOADER_LAYERS_ENABLE also hit the 32-bit game's DXVK, which crashed in it). Its
		// settings (log file, GPU-assisted / sync checks) come from vk_layer_settings.txt as usual (VK_LAYER_SETTINGS_PATH or the cwd).
		const char* validationLayer = "VK_LAYER_KHRONOS_validation";
		if (DevSwitches() && GetFileAttributesW((g_exeDir + L"\\NvrRtHelper.validate").c_str()) != INVALID_FILE_ATTRIBUTES) {
			instanceInfo.enabledLayerCount = 1;
			instanceInfo.ppEnabledLayerNames = &validationLayer;
			Log("validation: the Khronos validation layer is asked for (NvrRtHelper.validate)");
		}
		VK_CHECK(vkCreateInstance(&instanceInfo, nullptr, &vk.instance), "vkCreateInstance");

		uint32_t count = 0;
		vkEnumeratePhysicalDevices(vk.instance, &count, nullptr);
		std::vector<VkPhysicalDevice> devices(count);
		vkEnumeratePhysicalDevices(vk.instance, &count, devices.data());
		std::string whyNot;
		for (VkPhysicalDevice d : devices) {
			VkPhysicalDeviceIDProperties ids = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES };
			VkPhysicalDeviceProperties2 props = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &ids };
			vkGetPhysicalDeviceProperties2(d, &props);
			std::string why;
			const bool usable = DeviceUsable(d, why, requireRt);
			bool match;
			const char* how;
			if (luid && luidValid && ids.deviceLUIDValid) { match = !memcmp(ids.deviceLUID, luid, VK_LUID_SIZE); how = "adapter LUID"; }
			else if (uuid) { match = !memcmp(ids.deviceUUID, uuid, VK_UUID_SIZE); how = "device UUID"; }
			else { match = usable; how = requireRt ? "first RT GPU (probe)" : "first AssetServer GPU (probe)"; }
			Log("Vulkan device: %s (vendor 0x%04X, API %u.%u.%u): %s%s", props.properties.deviceName, props.properties.vendorID,
				VK_VERSION_MAJOR(props.properties.apiVersion), VK_VERSION_MINOR(props.properties.apiVersion), VK_VERSION_PATCH(props.properties.apiVersion),
				usable ? (requireRt ? "ray tracing OK" : "AssetServer OK") : why.c_str(), match && !vk.physical ? "  <- this one" : "");
			if (match && !vk.physical) {
				vk.matchedBy = how;
				if (!usable) whyNot = std::string(props.properties.deviceName) + ": " + why;
				vk.physical = d;
				vk.properties = props.properties;
				vk.ids = ids;
				vk.ids.pNext = nullptr;
			}
		}
		if (!vk.physical) { Status("Vulkan: the GPU the game uses was not found among %u Vulkan devices", count); return false; }
		if (!whyNot.empty()) { Status("%s on the game's GPU (%s, found by %s)", requireRt ? "no ray tracing" : "AssetServer unsupported", whyNot.c_str(), vk.matchedBy); return false; }

		if (requireRt) {
			VkPhysicalDeviceProperties2 props2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &vk.asProperties };
			vkGetPhysicalDeviceProperties2(vk.physical, &props2);
		}
		vkGetPhysicalDeviceMemoryProperties(vk.physical, &vk.memory);

		count = 0;
		vkGetPhysicalDeviceQueueFamilyProperties(vk.physical, &count, nullptr);
		std::vector<VkQueueFamilyProperties> families(count);
		vkGetPhysicalDeviceQueueFamilyProperties(vk.physical, &count, families.data());
		bool found = false;
		for (uint32_t i = 0; i < count && !found; i++) {
			if ((families[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) == (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) {
				vk.queueFamily = i;
				vk.timestampBits = families[i].timestampValidBits;
				found = true;
			}
		}
		if (!found) { Status("Vulkan: no graphics + compute queue"); return false; }

		std::vector<const char*> enabled = {
			VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME,
			VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME
		};
		if (requireRt) {
			enabled.push_back(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
			enabled.push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
			enabled.push_back(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
		}

		// UNOFFICIAL 2026-11-07 (ptaaa-omm) VK_EXT_opacity_micromap where the device has it (RTX 40 / 50 and other drivers that expose it;
		// it needs VK_KHR_synchronization2 under Vulkan 1.2): alpha-tested geometry's known-solid micro-triangles resolved in hardware
		// (NvrRtOmm.inl). Missing: nothing changes (the shaders' alpha test as before).
		VkPhysicalDeviceOpacityMicromapFeaturesEXT ommSupported = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPACITY_MICROMAP_FEATURES_EXT };
		bool ommExt = false, sync2Ext = false;
		if (requireRt) {
			uint32_t n = 0;
			vkEnumerateDeviceExtensionProperties(vk.physical, nullptr, &n, nullptr);
			std::vector<VkExtensionProperties> exts(n);
			vkEnumerateDeviceExtensionProperties(vk.physical, nullptr, &n, exts.data());
			ommExt = HasExtension(exts, VK_EXT_OPACITY_MICROMAP_EXTENSION_NAME);
			sync2Ext = HasExtension(exts, VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME);
		}

#ifdef VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME
		VkPhysicalDeviceMemoryPriorityFeaturesEXT memPrioSupported = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PRIORITY_FEATURES_EXT };
#endif
#ifdef VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME
		VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT pageableSupported = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT };
#endif
		void* supportedChain = (requireRt && ommExt) ? (void*)&ommSupported : nullptr;
#ifdef VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME
		memPrioSupported.pNext = supportedChain;
		supportedChain = &memPrioSupported;
#endif
#ifdef VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME
		pageableSupported.pNext = supportedChain;
		supportedChain = &pageableSupported;
#endif
		VkPhysicalDeviceVulkan12Features supported12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, supportedChain };
		VkPhysicalDeviceFeatures2 supported = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &supported12 };
		vkGetPhysicalDeviceFeatures2(vk.physical, &supported);
		vk.hasRt = requireRt;
		vk.hasBda = supported12.bufferDeviceAddress == VK_TRUE;
		vk.omm = requireRt && ommExt && sync2Ext && ommSupported.micromap == VK_TRUE;
		if (vk.omm) {
			VkPhysicalDeviceOpacityMicromapPropertiesEXT ommProps = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPACITY_MICROMAP_PROPERTIES_EXT };
			VkPhysicalDeviceProperties2 p2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &ommProps };
			vkGetPhysicalDeviceProperties2(vk.physical, &p2);
			vk.ommMaxLevel = ommProps.maxOpacity4StateSubdivisionLevel;
			vk.omm = vk.ommMaxLevel > 0;
		}
		if (vk.omm) {
			enabled.push_back(VK_EXT_OPACITY_MICROMAP_EXTENSION_NAME);
			enabled.push_back(VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME);
		}
		if (requireRt) {
			Log("opacity micromaps: VK_EXT_opacity_micromap %s, VK_KHR_synchronization2 %s, feature micromap %s, max 4-state subdivision level %u: %s",
				ommExt ? "yes" : "no", sync2Ext ? "yes" : "no", ommSupported.micromap ? "yes" : "no", vk.ommMaxLevel,
				vk.omm ? "enabled (alpha-tested geometry can get micromaps: NvrRtOmm.inl)" : "not available (the shaders' alpha test as before)");
		}

		VkPhysicalDeviceOpacityMicromapFeaturesEXT ommEnable = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPACITY_MICROMAP_FEATURES_EXT };
		ommEnable.micromap = VK_TRUE;
		VkPhysicalDeviceRayQueryFeaturesKHR rq = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR, vk.omm ? &ommEnable : nullptr };
		rq.rayQuery = VK_TRUE;
		VkPhysicalDeviceAccelerationStructureFeaturesKHR as = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR, &rq };
		as.accelerationStructure = VK_TRUE;
		VkPhysicalDeviceVulkan12Features features12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, requireRt ? (void*)&as : nullptr };
		features12.timelineSemaphore = VK_TRUE;
		features12.bufferDeviceAddress = (requireRt || vk.hasBda) ? VK_TRUE : VK_FALSE;
		features12.hostQueryReset = supported12.hostQueryReset;
		features12.descriptorBindingPartiallyBound = supported12.descriptorBindingPartiallyBound;
		// (2026-11-07, protocol 7) real textures: an array of the game's textures, written while earlier frames are in flight
		features12.runtimeDescriptorArray = supported12.runtimeDescriptorArray;
		features12.shaderSampledImageArrayNonUniformIndexing = supported12.shaderSampledImageArrayNonUniformIndexing;
		features12.descriptorBindingSampledImageUpdateAfterBind = supported12.descriptorBindingSampledImageUpdateAfterBind;
		features12.descriptorBindingUpdateUnusedWhilePending = supported12.descriptorBindingUpdateUnusedWhilePending;
		vk.partiallyBound = supported12.descriptorBindingPartiallyBound == VK_TRUE;
		vk.bindless = vk.partiallyBound && supported12.shaderSampledImageArrayNonUniformIndexing && supported12.descriptorBindingSampledImageUpdateAfterBind &&
			supported12.descriptorBindingUpdateUnusedWhilePending;
		VkPhysicalDeviceFeatures2 features = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &features12 };
		features.features.shaderStorageImageExtendedFormats = supported.features.shaderStorageImageExtendedFormats;
		features.features.shaderStorageImageWriteWithoutFormat = supported.features.shaderStorageImageWriteWithoutFormat;
		features.features.shaderStorageImageReadWithoutFormat = supported.features.shaderStorageImageReadWithoutFormat;
		features.features.shaderInt64 = supported.features.shaderInt64;
		features.features.samplerAnisotropy = supported.features.samplerAnisotropy;
		features.features.shaderSampledImageArrayDynamicIndexing = supported.features.shaderSampledImageArrayDynamicIndexing;

		float priority = 1.0f;
		VkDeviceQueueCreateInfo queueInfo = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
		queueInfo.queueFamilyIndex = vk.queueFamily;
		queueInfo.queueCount = 1;
		queueInfo.pQueuePriorities = &priority;
		// UNOFFICIAL 2026-11-10 --gpu-priority high / --measure (the extensions looked up again: the list above is out of scope here)
		VkDeviceQueueGlobalPriorityCreateInfoEXT globalPriority = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_EXT };
		globalPriority.globalPriority = VK_QUEUE_GLOBAL_PRIORITY_HIGH_EXT;
		const char* priorityExtension = nullptr;
		{
			uint32_t n = 0;
			vkEnumerateDeviceExtensionProperties(vk.physical, nullptr, &n, nullptr);
			std::vector<VkExtensionProperties> exts(n);
			vkEnumerateDeviceExtensionProperties(vk.physical, nullptr, &n, exts.data());
			if (g_highPriority) {
				if (HasExtension(exts, "VK_KHR_global_priority")) priorityExtension = "VK_KHR_global_priority";
				else if (HasExtension(exts, "VK_EXT_global_priority")) priorityExtension = "VK_EXT_global_priority";
				if (priorityExtension) { enabled.push_back(priorityExtension); queueInfo.pNext = &globalPriority; }
				else Log("GPU priority: the driver offers no global queue priority (VK_KHR/EXT_global_priority); the queue stays at the default");
			}
			if (g_measure && HasExtension(exts, "VK_EXT_calibrated_timestamps")) { enabled.push_back("VK_EXT_calibrated_timestamps"); g_calibratedExt = true; }
			if (HasExtension(exts, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME)) {
				enabled.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
				vk.hasMemoryBudget = true;
			}
#ifdef VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME
			if (HasExtension(exts, VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME) && memPrioSupported.memoryPriority == VK_TRUE) {
				enabled.push_back(VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME);
				vk.hasMemoryPriority = true;
			}
#endif
#ifdef VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME
			if (vk.hasMemoryPriority &&
				HasExtension(exts, VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME) &&
				pageableSupported.pageableDeviceLocalMemory == VK_TRUE) {
				enabled.push_back(VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME);
				vk.hasPageableMemory = true;
			}
#endif
		}
#ifdef VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME
		VkPhysicalDeviceMemoryPriorityFeaturesEXT memPrioEnable = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PRIORITY_FEATURES_EXT };
		memPrioEnable.memoryPriority = VK_TRUE;
		if (vk.hasMemoryPriority) {
			memPrioEnable.pNext = features12.pNext;
			features12.pNext = &memPrioEnable;
		}
#endif
#ifdef VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME
		VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT pageableEnable = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT };
		pageableEnable.pageableDeviceLocalMemory = VK_TRUE;
		if (vk.hasPageableMemory) {
			pageableEnable.pNext = features12.pNext;
			features12.pNext = &pageableEnable;
		}
#endif
		if (vk.hasMemoryBudget || vk.hasMemoryPriority || vk.hasPageableMemory) {
			Log("VRAM extensions: budget=%s priority=%s pageable=%s",
				vk.hasMemoryBudget ? "yes" : "no",
				vk.hasMemoryPriority ? "yes" : "no",
				vk.hasPageableMemory ? "yes" : "no");
		}
		VkDeviceCreateInfo deviceInfo = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &features };
		deviceInfo.queueCreateInfoCount = 1;
		deviceInfo.pQueueCreateInfos = &queueInfo;
		deviceInfo.enabledExtensionCount = (uint32_t)enabled.size();
		deviceInfo.ppEnabledExtensionNames = enabled.data();
		{
			VkResult created = vkCreateDevice(vk.physical, &deviceInfo, nullptr, &vk.device);
			if (priorityExtension && created == VK_ERROR_NOT_PERMITTED_EXT) {
				Log("GPU priority: %s HIGH is not permitted here; the queue stays at the default", priorityExtension);
				queueInfo.pNext = nullptr; priorityExtension = nullptr;
				created = vkCreateDevice(vk.physical, &deviceInfo, nullptr, &vk.device);
			}
			VK_CHECK(created, "vkCreateDevice");
			if (priorityExtension) Log("GPU priority: the queue is at %s HIGH", priorityExtension);
		}
		if (supported.features.samplerAnisotropy) vk.anisotropy = vk.properties.limits.maxSamplerAnisotropy;
		vkGetDeviceQueue(vk.device, vk.queueFamily, 0, &vk.queue);
		vk.importSemaphoreWin32Handle = (PFN_vkImportSemaphoreWin32HandleKHR)vkGetDeviceProcAddr(vk.device, "vkImportSemaphoreWin32HandleKHR");
		if (!vk.importSemaphoreWin32Handle) {
			Status("Vulkan: vkImportSemaphoreWin32HandleKHR missing");
			return false;
		}
		if (requireRt) {
			vk.createAs = (PFN_vkCreateAccelerationStructureKHR)vkGetDeviceProcAddr(vk.device, "vkCreateAccelerationStructureKHR");
			vk.destroyAs = (PFN_vkDestroyAccelerationStructureKHR)vkGetDeviceProcAddr(vk.device, "vkDestroyAccelerationStructureKHR");
			vk.buildSizes = (PFN_vkGetAccelerationStructureBuildSizesKHR)vkGetDeviceProcAddr(vk.device, "vkGetAccelerationStructureBuildSizesKHR");
			vk.asAddress = (PFN_vkGetAccelerationStructureDeviceAddressKHR)vkGetDeviceProcAddr(vk.device, "vkGetAccelerationStructureDeviceAddressKHR");
			vk.cmdBuildAs = (PFN_vkCmdBuildAccelerationStructuresKHR)vkGetDeviceProcAddr(vk.device, "vkCmdBuildAccelerationStructuresKHR");
			vk.cmdWriteAsProperties = (PFN_vkCmdWriteAccelerationStructuresPropertiesKHR)vkGetDeviceProcAddr(vk.device, "vkCmdWriteAccelerationStructuresPropertiesKHR");
			vk.cmdCopyAs = (PFN_vkCmdCopyAccelerationStructureKHR)vkGetDeviceProcAddr(vk.device, "vkCmdCopyAccelerationStructureKHR");
			if (!vk.createAs || !vk.destroyAs || !vk.buildSizes || !vk.asAddress || !vk.cmdBuildAs) {
				Status("Vulkan: RT entry points missing");
				return false;
			}
			if (vk.omm) {	// (2026-11-07, ptaaa-omm)
				vk.createMicromap = (PFN_vkCreateMicromapEXT)vkGetDeviceProcAddr(vk.device, "vkCreateMicromapEXT");
				vk.destroyMicromap = (PFN_vkDestroyMicromapEXT)vkGetDeviceProcAddr(vk.device, "vkDestroyMicromapEXT");
				vk.cmdBuildMicromaps = (PFN_vkCmdBuildMicromapsEXT)vkGetDeviceProcAddr(vk.device, "vkCmdBuildMicromapsEXT");
				vk.micromapBuildSizes = (PFN_vkGetMicromapBuildSizesEXT)vkGetDeviceProcAddr(vk.device, "vkGetMicromapBuildSizesEXT");
				if (!vk.createMicromap || !vk.destroyMicromap || !vk.cmdBuildMicromaps || !vk.micromapBuildSizes) {
					Log("opacity micromaps: the extension's entry points are missing: off");
					vk.omm = false;
				}
			}
			Log("device: %s, max %llu instances, %llu triangles a geometry, scratch alignment %u", vk.properties.deviceName,
				(unsigned long long)vk.asProperties.maxInstanceCount, (unsigned long long)vk.asProperties.maxPrimitiveCount,
				vk.asProperties.minAccelerationStructureScratchOffsetAlignment);
		} else {
			Log("device (AssetServer): %s (BDA=%s)", vk.properties.deviceName, vk.hasBda ? "yes" : "no");
		}
		return true;
	}

	int32_t FindMemoryType(const VulkanDevice& vk, uint32_t bits, VkMemoryPropertyFlags flags) {
		for (uint32_t i = 0; i < vk.memory.memoryTypeCount; i++)
			if ((bits & (1u << i)) && (vk.memory.memoryTypes[i].propertyFlags & flags) == flags) return (int32_t)i;
		return -1;
	}

	struct Buffer {
		VkBuffer		buffer = VK_NULL_HANDLE;
		VkDeviceMemory	memory = VK_NULL_HANDLE;
		VkDeviceSize	size = 0;
		uint64_t		address = 0;
		void*			mapped = nullptr;
	};

	bool CreateBuffer(const VulkanDevice& vk, VkDeviceSize size, VkBufferUsageFlags usage, bool hostVisible, Buffer& out, bool deviceAddress = true) {
		const bool useBda = deviceAddress && vk.hasBda;
		VkBufferCreateInfo info = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
		info.size = std::max<VkDeviceSize>(size, 256);
		info.usage = usage | (useBda ? VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT : 0u);
		VK_CHECK(vkCreateBuffer(vk.device, &info, nullptr, &out.buffer), "vkCreateBuffer");
		VkMemoryRequirements req = {};
		vkGetBufferMemoryRequirements(vk.device, out.buffer, &req);
		int32_t type = FindMemoryType(vk, req.memoryTypeBits, hostVisible ? (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
			: VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
		if (type < 0) type = FindMemoryType(vk, req.memoryTypeBits, 0);
		if (type < 0) { Status("Vulkan: no memory type for a buffer"); return false; }
		VkMemoryAllocateFlagsInfo flags = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO };
		flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
		VkMemoryAllocateInfo alloc = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, useBda ? &flags : nullptr };
		alloc.allocationSize = req.size;
		alloc.memoryTypeIndex = (uint32_t)type;
		VK_CHECK(vkAllocateMemory(vk.device, &alloc, nullptr, &out.memory), "vkAllocateMemory (buffer)");
		VK_CHECK(vkBindBufferMemory(vk.device, out.buffer, out.memory, 0), "vkBindBufferMemory");
		if (useBda) {
			VkBufferDeviceAddressInfo addressInfo = { VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO };
			addressInfo.buffer = out.buffer;
			out.address = vkGetBufferDeviceAddress(vk.device, &addressInfo);
		} else {
			out.address = 0;
		}
		out.size = info.size;
		if (hostVisible) VK_CHECK(vkMapMemory(vk.device, out.memory, 0, VK_WHOLE_SIZE, 0, &out.mapped), "vkMapMemory");
		return true;
	}

	void DestroyBuffer(const VulkanDevice& vk, Buffer& b) {
		if (b.buffer) vkDestroyBuffer(vk.device, b.buffer, nullptr);
		if (b.memory) vkFreeMemory(vk.device, b.memory, nullptr);
		b = Buffer();
	}

	// The memory of every bottom-level structure: 64 MB blocks, first fit, 256-byte aligned pieces.
	struct StructurePool {
		struct Block { Buffer buffer; std::map<VkDeviceSize, VkDeviceSize> free; VkDeviceSize size = 0; };
		std::vector<Block> blocks;
		VkDeviceSize used = 0, total = 0;	// in structures / in blocks
		uint32_t returned = 0;				// empty blocks given back (2026-10-30)

		bool Allocate(const VulkanDevice& vk, VkDeviceSize size, uint32_t& block, VkDeviceSize& offset) {
			size = AlignUp(size, 256);
			for (uint32_t b = 0; b < blocks.size(); b++) {
				if (!blocks[b].buffer.buffer) continue;	// given back (Free): reused below
				for (auto it = blocks[b].free.begin(); it != blocks[b].free.end(); ++it) {
					if (it->second < size) continue;
					block = b;
					offset = it->first;
					const VkDeviceSize rest = it->second - size, at = it->first + size;
					blocks[b].free.erase(it);
					if (rest) blocks[b].free[at] = rest;
					used += size;
					return true;
				}
			}
			Block nb;
			const VkDeviceSize blockSize = std::max(kPoolBlock, size);
			if (!CreateBuffer(vk, blockSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, false, nb.buffer)) return false;
			if (blockSize > size) nb.free[size] = blockSize - size;
			nb.size = blockSize;
			block = (uint32_t)blocks.size();
			for (uint32_t b = 0; b < blocks.size(); b++) if (!blocks[b].buffer.buffer) { block = b; break; }
			if (block == blocks.size()) blocks.push_back(nb); else blocks[block] = nb;
			total += blockSize;
			offset = 0;
			used += size;
			Log("structure memory: block %u of %llu MB", block, (unsigned long long)(blockSize >> 20));
			return true;
		}

		void Free(const VulkanDevice& vk, uint32_t block, VkDeviceSize offset, VkDeviceSize size) {
			size = AlignUp(size, 256);
			auto& free = blocks[block].free;
			auto it = free.emplace(offset, size).first;
			auto next = std::next(it);
			if (next != free.end() && it->first + it->second == next->first) { it->second += next->second; free.erase(next); }
			if (it != free.begin()) {
				auto prev = std::prev(it);
				if (prev->first + prev->second == it->first) { prev->second += it->second; free.erase(it); }
			}
			used -= size;
			// a block with nothing in it goes back to the driver (not the first: the usual scene keeps it busy anyway)
			if (block > 0 && free.size() == 1 && free.begin()->first == 0 && free.begin()->second == blocks[block].size) {
				total -= blocks[block].size;
				DestroyBuffer(vk, blocks[block].buffer);
				blocks[block].free.clear();
				blocks[block].size = 0;
				returned++;
			}
		}
	};

	struct Geometry {
		VkAccelerationStructureKHR	as = VK_NULL_HANDLE;
		uint64_t					address = 0;
		uint32_t					block = 0;
		VkDeviceSize				offset = 0, size = 0;
		uint32_t					triangles = 0;
		uint32_t					vertexOffset = NVR_RT_NO_DATA;	// words in the geometry data (binding 11)
		uint32_t					indexOffset = NVR_RT_NO_DATA;
		uint32_t					uvOffset = NVR_RT_NO_DATA;		// the texcoords (float2), alpha-tested geometry only
		uint32_t					dataWords = 0;
		uint32_t					vertices = 0;
		bool						dynamic = false;				// built with ALLOW_UPDATE: later frames refit it in place
		bool						compacted = false;
		uint32_t					opFlags = 0;					// UNOFFICIAL 2026-11-03: NVR_RT_OP_FLAG_* of its build (the capture rebuilds it the same way)
		// UNOFFICIAL 2026-11-07 (perf-reflfix) smooth vertex normals: `vertices` words just BEFORE vertexOffset (allocated with the data:
		// the block starts at vertexOffset - normalWords), one packed normal a vertex (RtNormals.comp); normalsReady once packed. The
		// records of instances traced through it carry NVR_RT_RECORD_GEO_NORMALS in their geometryId (NvrRtProtocol.h).
		uint32_t					normalWords = 0;
		bool						normalsReady = false;
	};
	// The geometry data words a geometry owns (its normals block first)
	inline uint32_t DataBase(const Geometry& g) { return g.vertexOffset == NVR_RT_NO_DATA ? NVR_RT_NO_DATA : g.vertexOffset - g.normalWords; }

	// The geometry data's words: first fit.
	struct WordPool {
		std::map<uint32_t, uint32_t> free;	// offset -> count
		void Init(uint32_t words) { free.clear(); free[0] = words; }
		uint32_t Allocate(uint32_t words) {
			for (auto it = free.begin(); it != free.end(); ++it) {
				if (it->second < words) continue;
				const uint32_t at = it->first, rest = it->second - words;
				free.erase(it);
				if (rest) free[at + words] = rest;
				return at;
			}
			return NVR_RT_NO_DATA;
		}
		void Free(uint32_t at, uint32_t words) {
			if (at == NVR_RT_NO_DATA || !words) return;
			auto it = free.emplace(at, words).first;
			auto next = std::next(it);
			if (next != free.end() && it->first + it->second == next->first) { it->second += next->second; free.erase(next); }
			if (it != free.begin()) {
				auto prev = std::prev(it);
				if (prev->first + prev->second == it->first) { prev->second += it->second; free.erase(it); }
			}
		}
	};

	struct SharedImage {
		VkImage			image = VK_NULL_HANDLE;
		VkDeviceMemory	memory = VK_NULL_HANDLE;
		VkImageView		view = VK_NULL_HANDLE;
		VkFormat		format = VK_FORMAT_UNDEFINED;
		uint32_t		width = 0, height = 0;
		uint32_t		usage = 0;			// UNOFFICIAL 2026-11-03: as imported (the capture notes it)
	};

	// The importer's VkImage must have the exporter's layout. The game's driver is the 32-bit one, this is the 64-bit one: with the
	// same create info they may still disagree on the size (2026-10-28, AMD 25.10: a 1280x720 R32F image is 3686400 bytes in the
	// game, 3957104 here = compression metadata the 32-bit driver did not add). So: the exporter's create info first; if that needs
	// more memory than the game allocated, variants that commonly switch the metadata off (the usage bits that ask for it, a
	// mutable format), taking the first whose size is EXACTLY the game's (the same size = the same plain layout).
	bool ImportImage(const VulkanDevice& vk, const NvrRtImageDesc& d, uint32_t index, SharedImage& out) {
		VkExternalMemoryImageCreateInfo external = { VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO };
		external.handleTypes = (VkExternalMemoryHandleTypeFlags)d.handleType;
		VkFormat viewFormat = (VkFormat)d.vkFormat;
		VkImageFormatListCreateInfo formatList = { VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, &external };
		formatList.viewFormatCount = 1;
		formatList.pViewFormats = &viewFormat;
		struct Variant { const char* name; VkImageUsageFlags usageOff; VkImageCreateFlags flagsOn; bool list; };
		const Variant variants[] = {
			{ "as the game made it", 0, 0, false },
			{ "without colour attachment use", VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, 0, false },
			{ "mutable format", 0, VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT, false },
			{ "mutable format, one view format", 0, VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT, true },
			{ "without colour attachment use, mutable format", VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT, false },
			{ "without sampled / colour attachment use", VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, 0, false },
		};
		VkMemoryRequirements requirements = {};
		const Variant* chosen = nullptr;
		for (const Variant& v : variants) {
			VkImageCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, v.list ? (const void*)&formatList : (const void*)&external };
			info.flags = d.flags | v.flagsOn;
			info.imageType = VK_IMAGE_TYPE_2D;
			info.format = (VkFormat)d.vkFormat;
			info.extent = { d.width, d.height, 1 };
			info.mipLevels = 1;
			info.arrayLayers = 1;
			info.samples = VK_SAMPLE_COUNT_1_BIT;
			info.tiling = (VkImageTiling)d.tiling;
			info.usage = d.usage & ~v.usageOff;
			info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
			info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
			VkImage image = VK_NULL_HANDLE;
			if (vkCreateImage(vk.device, &info, nullptr, &image) != VK_SUCCESS) continue;
			vkGetImageMemoryRequirements(vk.device, image, &requirements);
			const bool typeOk = (requirements.memoryTypeBits & (1u << d.memoryTypeIndex)) != 0;
			const bool fits = &v == &variants[0] ? requirements.size <= d.allocationSize : requirements.size == d.allocationSize;
			if (typeOk && fits) { out.image = image; chosen = &v; break; }
			Log("shared image %u (%ux%u, format %u, usage 0x%X, flags 0x%X): %s needs %llu bytes (types 0x%X), the game's is %llu (type %u)",
				index, d.width, d.height, d.vkFormat, info.usage, info.flags, v.name, (unsigned long long)requirements.size, requirements.memoryTypeBits,
				(unsigned long long)d.allocationSize, d.memoryTypeIndex);
			vkDestroyImage(vk.device, image, nullptr);
		}
		if (!out.image) {
			Status("Vulkan: shared image %u (%ux%u, format %u) does not fit the game's allocation in any layout this driver offers (see the log)",
				index, d.width, d.height, d.vkFormat);
			return false;
		}
		if (chosen != &variants[0]) Log("shared image %u imported %s (the 64-bit driver's default layout differs from the game's)", index, chosen->name);
		VkMemoryDedicatedAllocateInfo dedicated = { VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO };
		dedicated.image = out.image;
		VkImportMemoryWin32HandleInfoKHR import = { VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR, d.dedicated ? &dedicated : nullptr };
		import.handleType = (VkExternalMemoryHandleTypeFlagBits)d.handleType;
		import.handle = (HANDLE)(uintptr_t)d.handle;
		VkMemoryAllocateInfo alloc = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &import };
		alloc.allocationSize = d.allocationSize;
		alloc.memoryTypeIndex = d.memoryTypeIndex;
		VK_CHECK(vkAllocateMemory(vk.device, &alloc, nullptr, &out.memory), "vkAllocateMemory (import)");
		CloseHandle((HANDLE)(uintptr_t)d.handle);
		VK_CHECK(vkBindImageMemory(vk.device, out.image, out.memory, 0), "vkBindImageMemory (shared)");
		VkImageViewCreateInfo view = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
		view.image = out.image;
		view.viewType = VK_IMAGE_VIEW_TYPE_2D;
		view.format = (VkFormat)d.vkFormat;
		view.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
		VK_CHECK(vkCreateImageView(vk.device, &view, nullptr, &out.view), "vkCreateImageView (shared)");
		out.format = (VkFormat)d.vkFormat;
		out.width = d.width;
		out.height = d.height;
		out.usage = d.usage & ~chosen->usageOff;
		Log("imported shared image %u: %ux%u, format %u, %llu bytes, memory type %u", index, d.width, d.height, d.vkFormat,
			(unsigned long long)d.allocationSize, d.memoryTypeIndex);
		return true;
	}

	bool ImportTimeline(const VulkanDevice& vk, uint64_t handle, const char* name, VkSemaphore& out) {
		VkSemaphoreTypeCreateInfo type = { VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO };
		type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
		VkSemaphoreCreateInfo info = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type };
		VK_CHECK(vkCreateSemaphore(vk.device, &info, nullptr, &out), "vkCreateSemaphore (shared)");
		VkImportSemaphoreWin32HandleInfoKHR import = { VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR };
		import.semaphore = out;
		import.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT;
		import.handle = (HANDLE)(uintptr_t)handle;
		VK_CHECK(vk.importSemaphoreWin32Handle(vk.device, &import), "vkImportSemaphoreWin32HandleKHR");
		CloseHandle((HANDLE)(uintptr_t)handle);
		Log("imported the %s semaphore", name);
		return true;
	}

	void FullBarrier(VkCommandBuffer cmd) {
		VkMemoryBarrier b = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
		b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
		b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &b, 0, nullptr, 0, nullptr);
	}
	void ComputeBarrier(VkCommandBuffer cmd) {
		VkMemoryBarrier b = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
		b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
		b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &b, 0, nullptr, 0, nullptr);
	}

	uint32_t Average(const uint64_t* values, uint32_t count) {
		const uint32_t n = std::min(count, 64u);
		if (!n) return 0;
		uint64_t sum = 0;
		for (uint32_t i = 0; i < n; i++) sum += values[i];
		return (uint32_t)(sum / n);
	}

	// ---------------------------------------------------------------------------------------------------------------------
	// The helper proper.

	struct Slot {
		VkCommandBuffer	cmd = VK_NULL_HANDLE;
		int64_t			tWake = 0, tSubmit = 0, tOutSeen = 0, tFenceSeen = 0;
		VkFence			fence = VK_NULL_HANDLE;	// (2026-11-10 --measure / --signal cpu) this slot's submission's fence	// (2026-11-10 --measure) QPC ticks of this slot's frame
		uint64_t		frame = 0;			// the frame last submitted from this slot (0 = none)
		Buffer			instances;			// host-visible VkAccelerationStructureInstanceKHR[NVR_RT_MAX_INSTANCES]
		Buffer			constants;			// host-visible, NVR_RT_PASS_CONSTANTS per pass
		Buffer			records;			// host-visible NvrRtInstanceRecord[NVR_RT_MAX_INSTANCES] (binding 10)
		VkDescriptorSet	sets[NVR_RT_MAX_PASSES] = {};
		struct PassBindingSig {
			bool valid = false;
			VkAccelerationStructureKHR tlas = VK_NULL_HANDLE;
			VkBuffer geoBuf = VK_NULL_HANDLE;
			VkBuffer scratchBuf = VK_NULL_HANDLE;
			uint32_t imageCount = 0;
			VkImageView views[NVR_RT_PASS_IMAGES_MAX] = {};
		};
		PassBindingSig	passSigs[NVR_RT_MAX_PASSES] = {};
		bool			measured[3] = {};	// which sections had work (build, scene, trace) in that frame
		uint32_t		passShaders[NVR_RT_MAX_PASSES] = {};	// the shader of each timed pass (timestamp 4 + i after it)
		uint32_t		passesStamped = 0;
		std::vector<std::pair<uint32_t, VkAccelerationStructureKHR>> compactAsked;	// query i = this geometry (id, the structure asked about)
	};

	struct CompactReady { uint32_t id; VkAccelerationStructureKHR as; VkDeviceSize size; };

	// UNOFFICIAL 2026-11-03 (claude/rt-replay) frame capture: what to capture, read from a small text file next to the exe, one
	// "key value" a line (# starts a comment), every key optional:
	//   frame  <N>        the first helper frame (exchange) that may be captured
	//   shader <text>     only frames with a pass whose .spv path contains this (any case), e.g. RtPathTrace
	//   skip   <K>        pass over the first K frames that match (let an accumulation settle)
	//   count  <C>        captures in a row (default 1)
	//   out    <folder>   where the .nvrcap goes (default: next to the exe)
	// NvrRtHelper.capture-at is read once at start (it stays: a bench copies it in with the helper); NvrRtHelper.capture is looked for
	// every 60 frames and deleted when read (drop it in while the game runs). No file: nothing else happens (one file check a second).
	struct CaptureSpec {
		bool			armed = false;
		uint64_t		minFrame = 0;
		std::string		shader;
		uint32_t		skip = 0;
		uint32_t		count = 1;
		std::wstring	out;
	};

	struct CaptureRegion { uint32_t tag, index; VkDeviceSize offset, size; };	// a chunk the GPU copies into the capture buffer

	struct Capture {
		CaptureSpec		spec;
		bool			active = false;		// the frame being recorded is captured
		Buffer			buffer;				// host-visible: the images before / after the passes, the geometry data
		std::vector<CaptureRegion> regions;
		std::vector<uint8_t> meta;			// the CPU chunks (images' descriptions, geometries, instances, records, passes, shaders)
		NvrRtCaptureHeader header = {};
		uint32_t		written = 0;
	};

	struct PendingFree { uint64_t frame; Geometry geometry; };

	// (2026-11-07, protocol 7) real textures (NvrRtTextures.inl)
	struct RealTexture { VkImage image = VK_NULL_HANDLE; VkDeviceMemory memory = VK_NULL_HANDLE; VkImageView view = VK_NULL_HANDLE; VkDeviceSize bytes = 0;
		uint32_t width = 0, height = 0, levels = 0;
		bool srgb = false;
		uint64_t serial = 0; };	// (2026-11-07, ptaaa-omm) a new one each upload: a micromap made from a texture is stale once its id holds another
	struct PendingTextureFree { uint64_t frame; RealTexture texture; };
	struct RealTextures {
		VkDescriptorSetLayout layout = VK_NULL_HANDLE;
		VkDescriptorPool	pool = VK_NULL_HANDLE;
		VkDescriptorSet		sets[kCmdRing] = {};	// set 1, one per command slot (its own table)
		VkSampler			sampler = VK_NULL_HANDLE;
		Buffer				tables[kCmdRing];		// host visible uvec4[NVR_RT_TEX_TABLE_SLOTS]: this slot's copy of `table`
		Buffer				uploads[kCmdRing];		// host visible, a staging region's size: the frame's texture bytes
		uint32_t			table[NVR_RT_TEX_TABLE_SLOTS][4] = {};
		std::vector<RealTexture> textures;			// by id
		std::vector<PendingTextureFree> frees;
		const uint8_t*		staging = nullptr;		// the "<base>-tex" block (read only)
		uint32_t			stagingRegion = 0;		// bytes a frame ring slot
		std::vector<uint8_t> bytes;					// this frame's texture bytes, copied out before consumedFrame
		std::vector<uint32_t> offsets;				// per op: where its bytes start in `bytes` (~0: none)
		uint64_t			alive = 0, aliveBytes = 0, uploaded = 0, refused = 0;
		uint64_t			serials = 0;				// (2026-11-07, ptaaa-omm) RealTexture::serial's counter
		bool				loggedFirst = false;
		struct GpuCopy { VkImage src, dst; std::vector<VkImageCopy> regions; };
		std::vector<GpuCopy> gpuCopies;				// this frame's copies out of the transfer image (bytes 0 ops)
	};

	struct Helper {
		VulkanDevice	vk;
		VkResult (VKAPI_PTR* getCalibrated)(VkDevice, uint32_t, const VkCalibratedTimestampInfoEXT*, uint64_t*, uint64_t*) = nullptr;	// (--measure)
		double			mWakeToSubmit = 0, mSubmitToStart = 0, mWork = 0, mEndToSeen = 0, mSubmitToStartMax = 0, mEndToSeenMax = 0; uint32_t mCount = 0;
		double			mEndToFence = 0, mEndToFenceMax = 0;
		SharedImage		images[NVR_RT_MAX_IMAGES];
		uint32_t		imageCount = 0;
		VkSemaphore		inputsReady = VK_NULL_HANDLE, outputReady = VK_NULL_HANDLE;
		uint64_t		lastSubmitted = 0;	// (2026-11-07 rt-shutdown) the last frame whose submission went out (it signals outputReady = that)
		VkCommandPool	pool = VK_NULL_HANDLE;
		VkQueryPool		queries = VK_NULL_HANDLE;
		Slot			slots[kCmdRing];
		Buffer			staging;			// the arena's rows, copied out every frame that builds
		Buffer			scratch;			// build scratch (bottom levels, then the top level)
		Buffer			tlasStorage;
		VkAccelerationStructureKHR tlas = VK_NULL_HANDLE;
		VkDeviceSize	tlasScratch = 0;
		std::vector<VkAccelerationStructureInstanceKHR> lastTlasInstances;
		std::vector<VkAccelerationStructureInstanceKHR> currTlasInstances;
		bool			lastTlasValid = false;
		uint64_t		tlasSkipped = 0;
		StructurePool	structures;
		Buffer			geometryData;		// binding 11
		Buffer			scratchStore;		// (2026-11-07, protocol 6) binding 20: the passes' own state, zero at start, kept between frames
		bool			scratchCleared = false;
		WordPool		dataWords;
		std::unordered_map<uint32_t, Geometry> geometries;
		std::vector<PendingFree> pendingFrees;
		uint64_t		triangles = 0;
		VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
		VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
		VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
		std::vector<VkPipeline> pipelines;	// per shader index (null: not loaded yet or failed)
		std::vector<bool>	pipelineTried;
		std::vector<int8_t>	shaderUsesScratch;	// -1 unknown, 0 no, 1 uses binding 20 (scratchStore)
		uint64_t		gpuUs[64] = {}, buildUs[64] = {}, sceneUs[64] = {}, traceUs[64] = {}, responseUs[64] = {};
		uint32_t		gpuCount = 0, buildCount = 0, sceneCount = 0, traceCount = 0, responseCount = 0;
		bool			loggedFirst = false;
		uint64_t		passUs[NVR_RT_MAX_SHADERS] = {};		// per shader: GPU time of its passes, summed until the next report
		uint32_t		passRuns[NVR_RT_MAX_SHADERS] = {};
		uint64_t		refits = 0, fullBuilds = 0;	// dynamic (actor) geometry: in-place updates / full builds
		uint64_t		duplicateBuilds = 0;		// (2026-11-06) BUILD ops skipped: a later op for the same id this frame
		VkQueryPool		compactQueries = VK_NULL_HANDLE;	// compacted sizes, kCompactPerSlot a slot (2026-10-30)
		// The arena guard (RtArenaGuard.comp, 2026-10-30): indices clamped before every build; a stale arena (sequence texel) emptied
		VkPipelineLayout guardLayout = VK_NULL_HANDLE;
		VkPipeline		guardPipeline = VK_NULL_HANDLE;
		Buffer			guardResult;		// 2 uints a slot, host visible: [0] stale indices, [1] out-of-range indices
		// UNOFFICIAL 2026-11-07 (perf-reflfix) the smooth vertex normals (RtNormals.comp): geometries waiting for theirs (static ones the
		// frame's budget left over), and what was made (logged every 600 frames)
		VkPipelineLayout normalsLayout = VK_NULL_HANDLE;
		VkPipeline		normalsPipeline = VK_NULL_HANDLE;
		std::vector<uint32_t> normalsWaiting;
		uint64_t		normalsMade = 0, normalsRefreshed = 0, normalsVertices = 0, normalsNoRoom = 0;
		uint64_t		staleFrames = 0, rangeFrames = 0;
		bool			toldStale = false, toldRange = false;
		std::vector<CompactReady> compactReady;		// sizes read back, copied at the next frame
		uint64_t		compactedCount = 0, compactedBefore = 0, compactedAfter = 0;
		// Probe: the first build frame's first geometries read back from the staging (what the bottom levels were built from), logged once
		Buffer			probe;
		uint32_t		probeIds[3] = {}, probeVertices[3] = {}, probeTriangles[3] = {}, probeCount = 0;
		float			probeTransform[3][12] = {};
		int				probeSlot = -1;
		bool			probeDone = false;
		Capture			capture;			// UNOFFICIAL 2026-11-03 (claude/rt-replay): one frame's inputs to a file on request
		NvrRtFrame		frame;				// this frame's record, copied out of the ring (2 MB: on the heap via Helper)
		RealTextures	tex;				// (2026-11-07, protocol 7) set 1: the game's own textures
	};

#include "NvrRtTextures.inl"	// UNOFFICIAL 2026-11-07 (protocol 7) real textures: set 1

	// UNOFFICIAL 2026-11-10 (experiment, measured through the capture replay): the scene's top level is rebuilt every frame; with
	// NVR_RT_TLAS_FAST_TRACE in the environment it is built for tracing speed (PREFER_FAST_TRACE) instead of build speed. One function:
	// the size query, the live build and the replay's build must ask with the same flags.
	VkBuildAccelerationStructureFlagsKHR TlasBuildFlags() {
		static const bool fastBuild = getenv("NVR_RT_TLAS_FAST_BUILD") != nullptr;
		return fastBuild ? VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR : VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
	}
	bool CreateTlas(Helper& h) {
		VkAccelerationStructureGeometryKHR geometry = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR };
		geometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
		geometry.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
		VkAccelerationStructureBuildGeometryInfoKHR build = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR };
		build.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
		build.flags = TlasBuildFlags();
		build.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
		build.geometryCount = 1;
		build.pGeometries = &geometry;
		const uint32_t maxCount = NVR_RT_MAX_INSTANCES;
		VkAccelerationStructureBuildSizesInfoKHR sizes = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR };
		h.vk.buildSizes(h.vk.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &build, &maxCount, &sizes);
		if (!CreateBuffer(h.vk, sizes.accelerationStructureSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, false, h.tlasStorage)) return false;
		VkAccelerationStructureCreateInfoKHR info = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR };
		info.buffer = h.tlasStorage.buffer;
		info.size = sizes.accelerationStructureSize;
		info.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
		VK_CHECK(h.vk.createAs(h.vk.device, &info, nullptr, &h.tlas), "vkCreateAccelerationStructureKHR (scene)");
		h.tlasScratch = sizes.buildScratchSize;
		Log("scene: up to %u instances, %llu KB structure, %llu KB scratch", maxCount, (unsigned long long)(sizes.accelerationStructureSize >> 10),
			(unsigned long long)(sizes.buildScratchSize >> 10));
		return true;
	}

	bool EnsureScratch(Helper& h, VkDeviceSize size) {
		size += h.vk.asProperties.minAccelerationStructureScratchOffsetAlignment;
		if (h.scratch.size >= size) return true;
		vkQueueWaitIdle(h.vk.queue);	// rare: the old scratch may be in use by a frame in flight
		DestroyBuffer(h.vk, h.scratch);
		return CreateBuffer(h.vk, std::max<VkDeviceSize>(size, 16ull << 20), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false, h.scratch);
	}

	bool CreatePipelineLayout(Helper& h) {
		const uint32_t bindingCount = 2 + NVR_RT_PASS_IMAGES_MAX + 3;
		VkDescriptorSetLayoutBinding bindings[2 + NVR_RT_PASS_IMAGES_MAX + 3] = {};
		VkDescriptorBindingFlags flags[2 + NVR_RT_PASS_IMAGES_MAX + 3] = {};
		bindings[0] = { 0, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
		bindings[1] = { 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
		for (uint32_t i = 0; i < NVR_RT_PASS_IMAGES_MAX; i++) {	// images 0..7 at 2..9, 8..11 at 12..15 (records / geometry stay 10 / 11)
			const uint32_t at = i < NVR_RT_PASS_IMAGES ? 2 + i : 4 + i;
			bindings[at] = { NvrRtPassBinding(i), VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
			flags[at] = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
		}
		bindings[2 + NVR_RT_PASS_IMAGES] = { NVR_RT_BINDING_RECORDS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
		bindings[3 + NVR_RT_PASS_IMAGES] = { NVR_RT_BINDING_GEOMETRY, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
		bindings[2 + NVR_RT_PASS_IMAGES_MAX + 2] = { NVR_RT_BINDING_SCRATCH, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };	// (protocol 6)
		VkDescriptorSetLayoutBindingFlagsCreateInfo bindingFlags = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO };
		bindingFlags.bindingCount = bindingCount;
		bindingFlags.pBindingFlags = flags;
		VkDescriptorSetLayoutCreateInfo setInfo = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &bindingFlags };
		setInfo.bindingCount = bindingCount;
		setInfo.pBindings = bindings;
		VK_CHECK(vkCreateDescriptorSetLayout(h.vk.device, &setInfo, nullptr, &h.setLayout), "vkCreateDescriptorSetLayout");
		if (!RealTex::Create(h)) return false;	// (2026-11-07, protocol 7) set 1: real textures
		const VkDescriptorSetLayout setLayouts[2] = { h.setLayout, h.tex.layout };
		VkPipelineLayoutCreateInfo layoutInfo = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
		layoutInfo.setLayoutCount = 2;
		layoutInfo.pSetLayouts = setLayouts;
		VK_CHECK(vkCreatePipelineLayout(h.vk.device, &layoutInfo, nullptr, &h.pipelineLayout), "vkCreatePipelineLayout");
		const uint32_t sets = kCmdRing * NVR_RT_MAX_PASSES;
		VkDescriptorPoolSize sizes[4] = {
			{ VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, sets },
			{ VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, sets },
			{ VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, sets * NVR_RT_PASS_IMAGES_MAX },
			{ VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, sets * 3 } };
		VkDescriptorPoolCreateInfo poolInfo = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
		poolInfo.maxSets = sets;
		poolInfo.poolSizeCount = 4;
		poolInfo.pPoolSizes = sizes;
		VK_CHECK(vkCreateDescriptorPool(h.vk.device, &poolInfo, nullptr, &h.descriptorPool), "vkCreateDescriptorPool");
		for (Slot& s : h.slots) {
			VkDescriptorSetLayout layouts[NVR_RT_MAX_PASSES];
			for (uint32_t i = 0; i < NVR_RT_MAX_PASSES; i++) layouts[i] = h.setLayout;
			VkDescriptorSetAllocateInfo alloc = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
			alloc.descriptorPool = h.descriptorPool;
			alloc.descriptorSetCount = NVR_RT_MAX_PASSES;
			alloc.pSetLayouts = layouts;
			VK_CHECK(vkAllocateDescriptorSets(h.vk.device, &alloc, s.sets), "vkAllocateDescriptorSets");
		}
		return true;
	}

	// (2026-11-09) the pipeline cache: made from the file when its header is this GPU's and driver's (else empty); see g_pipelineCache
	void PipelineCacheOpen(const VulkanDevice& vk) {
		const std::wstring off = g_exeDir + L"\\NvrRtPipelines.off";
		if (GetFileAttributesW(off.c_str()) != INVALID_FILE_ATTRIBUTES) { Log("pipeline cache: off (NvrRtPipelines.off exists): every pipeline is built from its SPIR-V"); return; }
		std::vector<uint8_t> data;
		FILE* f = nullptr;
		if (_wfopen_s(&f, (g_exeDir + L"\\NvrRtPipelines.cache").c_str(), L"rb") == 0 && f) {
			fseek(f, 0, SEEK_END); const long n = ftell(f); fseek(f, 0, SEEK_SET);
			if (n > 32 && n < (64 << 20)) { data.resize((size_t)n); if (fread(data.data(), 1, data.size(), f) != data.size()) data.clear(); }
			fclose(f);
		}
		bool usable = false;
		if (data.size() > 32) {	// VkPipelineCacheHeaderVersionOne: size, version, vendor, device, the driver's cache UUID
			uint32_t head[4]; memcpy(head, data.data(), 16);
			usable = head[0] == 32u && head[1] == (uint32_t)VK_PIPELINE_CACHE_HEADER_VERSION_ONE && head[2] == vk.properties.vendorID &&
				head[3] == vk.properties.deviceID && memcmp(data.data() + 16, vk.properties.pipelineCacheUUID, VK_UUID_SIZE) == 0;
		}
		VkPipelineCacheCreateInfo info = { VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO };
		if (usable) { info.initialDataSize = data.size(); info.pInitialData = data.data(); }
		if (vkCreatePipelineCache(vk.device, &info, nullptr, &g_pipelineCache) != VK_SUCCESS) {
			g_pipelineCache = VK_NULL_HANDLE;
			if (usable) { info.initialDataSize = 0; info.pInitialData = nullptr; if (vkCreatePipelineCache(vk.device, &info, nullptr, &g_pipelineCache) != VK_SUCCESS) g_pipelineCache = VK_NULL_HANDLE; usable = false; }
		}
		g_pipelineCacheSaved = usable ? data.size() : 0;
		Log("pipeline cache: %s", !g_pipelineCache ? "could not be made: every pipeline is built from its SPIR-V" : usable ? "loaded from NvrRtPipelines.cache" :
			data.empty() ? "empty (no file yet): this start builds every pipeline and saves them" : "the file is another GPU's or driver's: this start builds every pipeline and saves them");
		if (usable) Log("pipeline cache: %u KB read", (unsigned)(data.size() >> 10));
	}

	// Written to a temporary file and moved over the old one (a helper stopped mid-write leaves the old file whole). when: for the log.
	void PipelineCacheSave(VkDevice device, const char* when) {
		if (!g_pipelineCache) return;
		size_t size = 0;
		if (vkGetPipelineCacheData(device, g_pipelineCache, &size, nullptr) != VK_SUCCESS || size <= 32 || size == g_pipelineCacheSaved) { g_pipelineCacheLive = true; return; }
		std::vector<uint8_t> data(size);
		if (vkGetPipelineCacheData(device, g_pipelineCache, &size, data.data()) != VK_SUCCESS) { g_pipelineCacheLive = true; return; }
		const std::wstring path = g_exeDir + L"\\NvrRtPipelines.cache", temp = path + L".tmp";
		FILE* f = nullptr;
		bool ok = _wfopen_s(&f, temp.c_str(), L"wb") == 0 && f;
		if (ok) { ok = fwrite(data.data(), 1, size, f) == size; fclose(f); }
		ok = ok && MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
		if (ok) g_pipelineCacheSaved = size;
		g_pipelineCacheLive = true;
		Log("pipeline cache: %s (%u KB, %s)", ok ? "saved" : "could NOT be written next to the helper (the next start builds the pipelines again)", (unsigned)(size >> 10), when);
	}

	// UNOFFICIAL 2026-11-11 (docs/next/RT-HELPER-STARTUP-2026-11-11.md, change A) the build of shader `index`'s pipeline, shared by
	// Pipeline() below and the start's worker threads (RunHelper). Thread safe: it reads the SPIR-V into its own buffer, makes its own module
	// and calls vkCreateComputePipelines with g_pipelineCache, which PipelineCacheOpen made with flags 0 (no EXTERNALLY_SYNCHRONIZED bit: the
	// driver synchronises it), and h.pipelineLayout, made before and only read. It logs "loaded" (Log takes g_logLock) and writes nothing
	// else that is shared: no Status(), no shaderFailures bit, no cache save, no h.pipelines / h.pipelineTried. A failure returns null with
	// its status line (the same text as before) in `failure`; the caller writes it with Status() and sets the shader's failure bit.
	VkPipeline BuildPipeline(Helper& h, uint32_t index, std::string& failure) {
		char line[512];
		char path[261] = {};
		memcpy(path, g_shared->shaderPaths[index], 260);
		FILE* f = nullptr;
		std::vector<uint32_t> code;
		if (fopen_s(&f, path, "rb") == 0 && f) {
			fseek(f, 0, SEEK_END);
			long n = ftell(f);
			fseek(f, 0, SEEK_SET);
			if (n > 0 && (n % 4) == 0) { code.resize((size_t)n / 4); fread(code.data(), 1, (size_t)n, f); }
			fclose(f);
		}
		if (code.empty() || code[0] != 0x07230203u) {
			snprintf(line, sizeof(line), "trace shader %u: cannot read SPIR-V from %s", index, path);
			failure = line;
			return VK_NULL_HANDLE;
		}
		VkShaderModuleCreateInfo moduleInfo = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
		moduleInfo.codeSize = code.size() * 4;
		moduleInfo.pCode = code.data();
		VkShaderModule module = VK_NULL_HANDLE;
		VkResult r = vkCreateShaderModule(h.vk.device, &moduleInfo, nullptr, &module);
		VkPipeline pipeline = VK_NULL_HANDLE;
		if (r == VK_SUCCESS) {
			VkComputePipelineCreateInfo info = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
			info.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
			info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
			info.stage.module = module;
			info.stage.pName = "main";
			info.layout = h.pipelineLayout;
			r = vkCreateComputePipelines(h.vk.device, g_pipelineCache, 1, &info, nullptr, &pipeline);
			vkDestroyShaderModule(h.vk.device, module, nullptr);
		}
		if (r != VK_SUCCESS) {
			snprintf(line, sizeof(line), "trace shader %u (%s): pipeline creation failed: %s", index, path, VkResultName(r));
			failure = line;
			return VK_NULL_HANDLE;
		}
		Log("trace shader %u loaded: %s", index, path);
		return pipeline;
	}

	// The pipeline of shader `index` (loaded from NVR's path on first use; a failure is logged once and skips its passes).
	VkPipeline Pipeline(Helper& h, uint32_t index) {
		if (index >= NVR_RT_MAX_SHADERS || index >= g_shared->shaderCount) return VK_NULL_HANDLE;
		if (h.pipelines.size() <= index) { h.pipelines.resize(index + 1, VK_NULL_HANDLE); h.pipelineTried.resize(index + 1, false); }
		if (h.pipelineTried[index]) return h.pipelines[index];
		h.pipelineTried[index] = true;
		std::string failure;
		const VkPipeline pipeline = BuildPipeline(h, index, failure);
		if (!failure.empty()) {
			Status("%s", failure.c_str());
			InterlockedOr64((volatile LONG64*)&g_shared->shaderFailures, (LONG64)(1ull << index));
			return VK_NULL_HANDLE;
		}
		if (g_pipelineCacheLive) PipelineCacheSave(h.vk.device, "a shader registered after the start");
		h.pipelines[index] = pipeline;
		return pipeline;
	}

	// Frees geometries whose last possible user (a frame in flight) has finished.
	void ReleaseFinished(Helper& h) {
		if (h.pendingFrees.empty() && h.tex.frees.empty()) return;
		uint64_t done = 0;
		vkGetSemaphoreCounterValue(h.vk.device, h.outputReady, &done);
		RealTex::ReleaseFinished(h, done);	// (2026-11-07, protocol 7)
		auto it = std::remove_if(h.pendingFrees.begin(), h.pendingFrees.end(), [&](const PendingFree& p) {
			if (p.frame > done) return false;
			if (p.geometry.as) {	// (2026-11-07, protocol 8: a DATA id's words have no structure)
				h.vk.destroyAs(h.vk.device, p.geometry.as, nullptr);
				h.structures.Free(h.vk, p.geometry.block, p.geometry.offset, p.geometry.size);
			}
			h.dataWords.Free(DataBase(p.geometry), p.geometry.dataWords + p.geometry.normalWords);	// (2026-11-07 perf-reflfix: with the normals block)
			return true;
		});
		h.pendingFrees.erase(it, h.pendingFrees.end());
	}

	namespace Displace { void DropCopiesOf(Helper& h, uint32_t id, uint64_t frame); }	// NvrRtDisplace.inl (2026-11-07, protocol 8)
	namespace Omm { void DropFor(Helper& h, uint32_t id, uint64_t frame); }	// NvrRtOmm.inl (2026-11-07 ptaaa-omm, protocol 9)

	void ReleaseGeometry(Helper& h, uint32_t id, uint64_t frame) {
		Displace::DropCopiesOf(h, id, frame);	// its displaced copies (built from the old data) go with it
		Omm::DropFor(h, id, frame);	// (2026-11-07 ptaaa-omm) and its micromap structures
		auto it = h.geometries.find(id);
		if (it == h.geometries.end()) return;
		h.triangles -= it->second.triangles;
		h.pendingFrees.push_back({ frame, it->second });	// frames up to this one may still trace it
		h.geometries.erase(it);
	}

	// UNOFFICIAL 2026-11-07 (perf-reflfix) the smooth vertex normals (RtNormals.comp) of the geometries in `now` (built or posed this frame)
	// and of static ones still waiting: one accumulator for all of them from the geometry data (freed once the frame is done), ACCUMULATE
	// per geometry, then PACK into each one's normals block. At most kNormalsBudget vertices a frame (a cell's load builds thousands of
	// meshes at once); static geometry over it waits for the next frames, posed actors simply keep last frame's normals.
	void MakeNormals(Helper& h, VkCommandBuffer cmd, const std::vector<uint32_t>& now, uint64_t frame) {
		if (!h.normalsPipeline || (now.empty() && h.normalsWaiting.empty())) return;
		const uint32_t kNormalsBudget = 1u << 20;
		struct Job { uint32_t id; Geometry* g; uint32_t acc; };
		std::vector<Job> jobs;
		std::vector<uint32_t> waiting;
		uint32_t vertices = 0;
		std::unordered_map<uint32_t, bool> taken;
		auto consider = [&](uint32_t id) {
			auto it = h.geometries.find(id);
			if (it == h.geometries.end() || !it->second.normalWords || it->second.vertexOffset == NVR_RT_NO_DATA || it->second.indexOffset == NVR_RT_NO_DATA) return;
			if (!taken.emplace(id, true).second) return;
			Geometry& g = it->second;
			if (!jobs.empty() && vertices + g.vertices > kNormalsBudget) {
				if (!g.dynamic || !g.normalsReady) waiting.push_back(id);	// (a posed actor with normals keeps them a frame)
				return;
			}
			jobs.push_back({ id, &g, vertices });
			vertices += g.vertices;
		};
		for (uint32_t id : h.normalsWaiting) consider(id);
		for (uint32_t id : now) consider(id);
		h.normalsWaiting.swap(waiting);
		if (jobs.empty()) return;
		uint32_t acc = h.dataWords.Allocate(3u * vertices);
		if (acc == NVR_RT_NO_DATA) {	// no room for the accumulator: everything waits (static) or keeps its old normals (posed)
			h.normalsNoRoom++;
			for (const Job& j : jobs) if (!j.g->dynamic || !j.g->normalsReady) h.normalsWaiting.push_back(j.id);
			return;
		}
		vkCmdFillBuffer(cmd, h.geometryData.buffer, (VkDeviceSize)acc * 4, (VkDeviceSize)vertices * 12, 0);
		FullBarrier(cmd);
		struct { uint64_t data; uint32_t vertexOffset, indexOffset, normalOffset, accOffset, vertices, triangles, mode; } push = {};
		push.data = h.geometryData.address;
		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, h.normalsPipeline);
		for (uint32_t mode = 0; mode < 2; mode++) {
			for (const Job& j : jobs) {
				const Geometry& g = *j.g;
				push.vertexOffset = g.vertexOffset; push.indexOffset = g.indexOffset; push.normalOffset = g.vertexOffset - g.normalWords;
				push.accOffset = acc + 3u * j.acc; push.vertices = g.vertices; push.triangles = g.triangles; push.mode = mode;
				vkCmdPushConstants(cmd, h.normalsLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
				vkCmdDispatch(cmd, ((mode ? g.vertices : g.triangles) + 63u) / 64u, 1u, 1u);
			}
			FullBarrier(cmd);
		}
		for (const Job& j : jobs) {
			if (j.g->normalsReady) h.normalsRefreshed++; else h.normalsMade++;
			j.g->normalsReady = true;
		}
		h.normalsVertices += vertices;
		Geometry temp;	// the accumulator's words: freed once this frame's commands are done
		temp.vertexOffset = acc;
		temp.dataWords = 3u * vertices;
		h.pendingFrees.push_back({ frame, temp });
	}

	// ---------------------------------------------------------------------------------------------------------------------
	// UNOFFICIAL 2026-11-03 (claude/rt-replay) frame capture: the frame's whole input (every shared image as the passes found it,
	// the geometry data the bottom levels were built from, the scene's instances and records, the passes, their SPIR-V) and the
	// images the passes wrote, into one .nvrcap file (NvrRtCapture.h) that `--replay` runs again without the game.

	// Bytes a texel of the formats NVR shares (0: unknown, not captured)
	uint32_t TexelBytes(VkFormat f) {
		switch (f) {
			case VK_FORMAT_R8_UNORM: return 1;
			case VK_FORMAT_R16_SFLOAT: case VK_FORMAT_R16_UNORM: case VK_FORMAT_R8G8_UNORM: return 2;
			case VK_FORMAT_R32_SFLOAT: case VK_FORMAT_R32_UINT: case VK_FORMAT_R16G16_SFLOAT: case VK_FORMAT_R16G16_UNORM:
			case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_B8G8R8A8_UNORM: case VK_FORMAT_R8G8B8A8_SRGB: case VK_FORMAT_B8G8R8A8_SRGB:
			case VK_FORMAT_A2B10G10R10_UNORM_PACK32: case VK_FORMAT_A2R10G10B10_UNORM_PACK32: case VK_FORMAT_B10G11R11_UFLOAT_PACK32: return 4;
			case VK_FORMAT_R32G32_SFLOAT: case VK_FORMAT_R16G16B16A16_SFLOAT: case VK_FORMAT_R16G16B16A16_UNORM: return 8;
			case VK_FORMAT_R32G32B32A32_SFLOAT: return 16;
			default: return 0;
		}
	}

	void AddChunk(std::vector<uint8_t>& out, uint32_t tag, uint32_t index, const void* data, size_t size) {
		NvrRtCaptureChunk c = { tag, index, (uint64_t)size };
		const size_t at = out.size();
		out.resize(at + sizeof(c) + ((size + 7) & ~(size_t)7), 0);
		memcpy(out.data() + at, &c, sizeof(c));
		if (size) memcpy(out.data() + at + sizeof(c), data, size);
	}

	// A capture spec from a file (false: no such file)
	bool ReadCaptureSpec(const std::wstring& path, CaptureSpec& spec) {
		if (!DevSwitches()) return false;
		FILE* f = nullptr;
		if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return false;
		spec = CaptureSpec();
		char line[1024];
		while (fgets(line, sizeof(line), f)) {
			char* hash = strchr(line, '#');
			if (hash) *hash = 0;
			char* key = line;
			while (*key == ' ' || *key == '\t') key++;
			char* value = key;
			while (*value && *value != ' ' && *value != '\t' && *value != '\r' && *value != '\n') value++;
			if (*value) *value++ = 0;
			while (*value == ' ' || *value == '\t') value++;
			size_t n = strlen(value);
			while (n && (value[n - 1] == '\r' || value[n - 1] == '\n' || value[n - 1] == ' ' || value[n - 1] == '\t')) value[--n] = 0;
			if (!_stricmp(key, "frame")) spec.minFrame = _strtoui64(value, nullptr, 10);
			else if (!_stricmp(key, "shader")) { spec.shader = value; std::transform(spec.shader.begin(), spec.shader.end(), spec.shader.begin(), ::tolower); }
			else if (!_stricmp(key, "skip")) spec.skip = (uint32_t)strtoul(value, nullptr, 10);
			else if (!_stricmp(key, "count")) spec.count = std::min(64u, std::max(1u, (uint32_t)strtoul(value, nullptr, 10)));	// (2026-11-17: at most 64 frames; each is hundreds of MB)
			else if (!_stricmp(key, "out") && n) {
				// 2026-11-17: a folder on this PC only. The trigger file can come with a download, and a network path
				// (\\host\share) sent the captured frames to someone's server; a path too long for the buffer left it unterminated.
				wchar_t wide[MAX_PATH] = {};
				const bool fits = MultiByteToWideChar(CP_ACP, 0, value, -1, wide, MAX_PATH) > 0;
				wide[MAX_PATH - 1] = 0;
				const bool network = wide[0] == L'\\' || wide[0] == L'/';	// (\\host, and \??\UNC\host: any path that starts with a slash)
				if (fits && !network) spec.out = wide;
				else Log("capture: out %s is not used (a network path, or too long): the capture goes next to the helper", value);
			}
		}
		fclose(f);
		spec.armed = true;
		Log("capture armed from %ls: frame >= %llu, shader '%s', skip %u, count %u, out %ls", path.c_str(), (unsigned long long)spec.minFrame,
			spec.shader.c_str(), spec.skip, spec.count, spec.out.empty() ? g_exeDir.c_str() : spec.out.c_str());
		return true;
	}

	// Whether this frame (h.frame, intact) is the one to capture; counts the skips down
	bool CaptureThisFrame(Helper& h, uint64_t frameNumber) {
		CaptureSpec& spec = h.capture.spec;
		if (!spec.armed || frameNumber < spec.minFrame) return false;
		if (!spec.shader.empty()) {
			bool any = false;
			for (uint32_t p = 0; p < h.frame.passCount && !any; p++) {
				const uint32_t shader = h.frame.passes[p].shader;
				if (shader >= NVR_RT_MAX_SHADERS) continue;
				char path[261] = {};
				memcpy(path, g_shared->shaderPaths[shader], 260);
				for (char* c = path; *c; c++) *c = (char)tolower((unsigned char)*c);
				any = strstr(path, spec.shader.c_str()) != nullptr;
			}
			if (!any) return false;
		}
		if (spec.skip) { spec.skip--; return false; }
		return true;
	}

	// In RecordFrame, after the scene build: the capture buffer, the "before" copies, the CPU chunks. False: not captured (logged).
	bool CaptureBefore(Helper& h, Slot& s, VkCommandBuffer cmd, uint32_t instanceCount) {
		Capture& c = h.capture;
		const NvrRtFrame& f = h.frame;
		c.regions.clear();
		c.meta.clear();
		uint32_t bound[NVR_RT_MAX_IMAGES] = {}, written[NVR_RT_MAX_IMAGES] = {};
		for (uint32_t p = 0; p < f.passCount; p++)
			for (uint32_t i = 0; i < std::min<uint32_t>(f.passes[p].imageCount, NVR_RT_PASS_IMAGES_MAX); i++) {
				const uint32_t image = NvrRtPassImage(f.passes[p], i);
				if (image >= NVR_RT_MAX_IMAGES) continue;
				bound[image] = 1;
				if (f.passes[p].writeMask & (1u << i)) written[image] = 1;
			}
		VkDeviceSize total = 0;
		for (uint32_t i = 0; i < h.imageCount; i++) {
			const SharedImage& im = h.images[i];
			NvrRtCaptureImage d = { (uint32_t)im.format, im.width, im.height, TexelBytes(im.format), 0, im.usage };
			if (bound[i]) d.flags |= NVR_RT_CAPTURE_IMAGE_BOUND;
			const bool copy = d.texelBytes && im.image && (i != NVR_RT_ARENA_IMAGE || bound[i]);	// the arena (64 MB) only when a pass reads it
			if (copy) {
				const VkDeviceSize size = (VkDeviceSize)im.width * im.height * d.texelBytes;
				d.flags |= NVR_RT_CAPTURE_IMAGE_BEFORE;
				c.regions.push_back({ NVR_RT_CHUNK_IMAGE_BEFORE, i, total, size });
				total += AlignUp(size, 256);
				if (written[i]) {
					d.flags |= NVR_RT_CAPTURE_IMAGE_AFTER;
					c.regions.push_back({ NVR_RT_CHUNK_IMAGE_AFTER, i, total, size });
					total += AlignUp(size, 256);
				}
			}
			else d.flags |= NVR_RT_CAPTURE_IMAGE_NO_COPY;
			AddChunk(c.meta, NVR_RT_CHUNK_IMAGE_DESC, i, &d, sizeof(d));
		}
		// every geometry alive (in id order: the same file for the same scene), its words copied in that order
		std::vector<NvrRtCaptureGeometry> geos;
		geos.reserve(h.geometries.size());
		uint32_t noData = 0;
		for (const auto& kv : h.geometries) {
			const Geometry& g = kv.second;
			NvrRtCaptureGeometry cg = { kv.first, g.vertices, g.triangles, g.vertexOffset, g.indexOffset, g.uvOffset, g.dataWords, g.opFlags,
				g.compacted ? 1u : 0u, 0 };
			if (g.vertexOffset == NVR_RT_NO_DATA || !g.dataWords) { cg.vertexOffset = cg.indexOffset = cg.uvOffset = NVR_RT_NO_DATA; cg.dataWords = 0; noData++; }
			geos.push_back(cg);
		}
		std::sort(geos.begin(), geos.end(), [](const NvrRtCaptureGeometry& a, const NvrRtCaptureGeometry& b) { return a.id < b.id; });
		std::vector<VkBufferCopy> dataCopies;
		VkDeviceSize dataBytes = 0;
		for (const NvrRtCaptureGeometry& g : geos) {
			if (!g.dataWords) continue;
			dataCopies.push_back({ (VkDeviceSize)g.vertexOffset * 4, total + dataBytes, (VkDeviceSize)g.dataWords * 4 });
			dataBytes += (VkDeviceSize)g.dataWords * 4;
		}
		c.regions.push_back({ NVR_RT_CHUNK_GEOMETRY_DATA, 0, total, dataBytes });
		total += AlignUp(dataBytes, 256);
		if (!CreateBuffer(h.vk, total, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, c.buffer)) {
			Log("capture: no %llu MB host-visible buffer: frame not captured", (unsigned long long)(total >> 20));
			c.buffer = Buffer();
			return false;
		}
		for (const CaptureRegion& r : c.regions) {
			if (r.tag != NVR_RT_CHUNK_IMAGE_BEFORE) continue;
			const SharedImage& im = h.images[r.index];
			VkBufferImageCopy copy = {};
			copy.bufferOffset = r.offset;
			copy.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
			copy.imageExtent = { im.width, im.height, 1 };
			vkCmdCopyImageToBuffer(cmd, im.image, VK_IMAGE_LAYOUT_GENERAL, c.buffer.buffer, 1, &copy);
		}
		if (!dataCopies.empty()) vkCmdCopyBuffer(cmd, h.geometryData.buffer, c.buffer.buffer, (uint32_t)dataCopies.size(), dataCopies.data());
		FullBarrier(cmd);	// the passes may write what was just copied

		AddChunk(c.meta, NVR_RT_CHUNK_GEOMETRIES, 0, geos.data(), geos.size() * sizeof(NvrRtCaptureGeometry));
		// the scene as built: the instance buffer's entries (the geometry id from the record next to it) and the records as bound
		std::vector<NvrRtInstance> instances(instanceCount);
		const VkAccelerationStructureInstanceKHR* built = (const VkAccelerationStructureInstanceKHR*)s.instances.mapped;
		const NvrRtInstanceRecord* records = (const NvrRtInstanceRecord*)s.records.mapped;
		for (uint32_t i = 0; i < instanceCount; i++) {
			memcpy(instances[i].transform, &built[i].transform, sizeof(instances[i].transform));
			instances[i].geometryId = records[i].geometryId;
			instances[i].customIndex = built[i].instanceCustomIndex;
			instances[i].mask = built[i].mask;
			instances[i].flags = built[i].flags;
		}
		AddChunk(c.meta, NVR_RT_CHUNK_INSTANCES, 0, instances.data(), instances.size() * sizeof(NvrRtInstance));
		AddChunk(c.meta, NVR_RT_CHUNK_RECORDS, 0, records, (size_t)instanceCount * sizeof(NvrRtInstanceRecord));
		AddChunk(c.meta, NVR_RT_CHUNK_PASSES, 0, f.passes, (size_t)f.passCount * sizeof(NvrRtPass));
		const uint32_t shaderCount = std::min<uint32_t>((uint32_t)g_shared->shaderCount, NVR_RT_MAX_SHADERS);
		for (uint32_t i = 0; i < shaderCount; i++) {
			char path[261] = {};
			memcpy(path, g_shared->shaderPaths[i], 260);
			AddChunk(c.meta, NVR_RT_CHUNK_SHADER_PATH, i, path, strlen(path) + 1);
			FILE* sf = nullptr;
			if (fopen_s(&sf, path, "rb") == 0 && sf) {
				std::vector<uint8_t> code;
				fseek(sf, 0, SEEK_END);
				const long n = ftell(sf);
				fseek(sf, 0, SEEK_SET);
				if (n > 0) { code.resize((size_t)n); code.resize(fread(code.data(), 1, (size_t)n, sf)); }
				fclose(sf);
				AddChunk(c.meta, NVR_RT_CHUNK_SHADER_CODE, i, code.data(), code.size());
			}
		}
		NvrRtCaptureHeader& hd = c.header;
		hd = NvrRtCaptureHeader();
		hd.magic = NVR_RT_CAPTURE_MAGIC;
		hd.version = NVR_RT_CAPTURE_VERSION;
		hd.protocol = NVR_RT_PROTOCOL_VERSION;
		hd.headerSize = sizeof(NvrRtCaptureHeader);
		hd.frame = f.frame;
		hd.imageCount = h.imageCount;
		hd.geometryCount = (uint32_t)geos.size();
		hd.instanceCount = instanceCount;
		hd.passCount = f.passCount;
		hd.shaderCount = shaderCount;
		hd.dataWords = kDataWords;
		hd.noDataGeometries = noData;
		strncpy_s(hd.device, h.vk.properties.deviceName, _TRUNCATE);
		return true;
	}

	// In RecordFrame, after the passes: the written images as the game gets them
	void CaptureAfter(Helper& h, VkCommandBuffer cmd) {
		Capture& c = h.capture;
		for (const CaptureRegion& r : c.regions) {
			if (r.tag != NVR_RT_CHUNK_IMAGE_AFTER) continue;
			const SharedImage& im = h.images[r.index];
			VkBufferImageCopy copy = {};
			copy.bufferOffset = r.offset;
			copy.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
			copy.imageExtent = { im.width, im.height, 1 };
			vkCmdCopyImageToBuffer(cmd, im.image, VK_IMAGE_LAYOUT_GENERAL, c.buffer.buffer, 1, &copy);
		}
		VkMemoryBarrier b = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
		b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		b.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &b, 0, nullptr, 0, nullptr);
	}

	// After the captured frame's submit: wait for it, then the file is written on a thread of its own (the game's next frames go on)
	void CaptureFinish(Helper& h, Slot& s, uint64_t frameNumber) {
		Capture& c = h.capture;
		c.active = false;
		VkSemaphoreWaitInfo wait = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO };
		wait.semaphoreCount = 1;
		wait.pSemaphores = &h.outputReady;
		wait.pValues = &frameNumber;
		const VkResult r = vkWaitSemaphores(h.vk.device, &wait, 10ull * 1000 * 1000 * 1000);
		if (r != VK_SUCCESS) { Log("capture: frame %llu did not finish in 10 s (%s): not written", (unsigned long long)frameNumber, VkResultName(r)); DestroyBuffer(h.vk, c.buffer); return; }
		// this frame's own pass times (the same timestamps WaitSlot reads later)
		std::vector<float> passMs;
		if (h.queries) {
			const uint32_t slot = (uint32_t)(&s - h.slots);
			uint64_t stamps[kQueriesPerSlot] = {};
			if (vkGetQueryPoolResults(h.vk.device, h.queries, slot * kQueriesPerSlot, kQueriesPerSlot, sizeof(stamps), stamps, sizeof(uint64_t),
				VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
				const uint64_t mask = h.vk.timestampBits >= 64 ? ~0ull : ((1ull << h.vk.timestampBits) - 1);
				for (uint32_t p = 0; p < s.passesStamped; p++)
					passMs.push_back((float)((double)((stamps[4 + p] - stamps[p == 0 ? 2 : 4 + p - 1]) & mask) * h.vk.properties.limits.timestampPeriod / 1e6));
			}
		}
		AddChunk(c.meta, NVR_RT_CHUNK_PASS_TIMES, 0, passMs.data(), passMs.size() * sizeof(float));
		size_t bytes = sizeof(NvrRtCaptureHeader) + c.meta.size();
		for (const CaptureRegion& rg : c.regions) bytes += sizeof(NvrRtCaptureChunk) + (size_t)AlignUp(rg.size, 8);
		std::vector<uint8_t>* file = new std::vector<uint8_t>();
		file->reserve(bytes);
		file->insert(file->end(), (const uint8_t*)&c.header, (const uint8_t*)&c.header + sizeof(c.header));
		file->insert(file->end(), c.meta.begin(), c.meta.end());
		for (const CaptureRegion& rg : c.regions) AddChunk(*file, rg.tag, rg.index, (const uint8_t*)c.buffer.mapped + rg.offset, (size_t)rg.size);
		DestroyBuffer(h.vk, c.buffer);
		c.meta.clear();
		c.regions.clear();
		const std::wstring folder = c.spec.out.empty() ? g_exeDir : c.spec.out;
		CreateDirectoryW(folder.c_str(), nullptr);
		wchar_t name[64];
		swprintf_s(name, L"\\NvrRtCapture-%llu.nvrcap", (unsigned long long)frameNumber);
		const std::wstring path = folder + name;
		std::string passes;
		for (uint32_t p = 0; p < c.header.passCount; p++) {
			const NvrRtPass& pass = h.frame.passes[p];
			const char* sp = pass.shader < NVR_RT_MAX_SHADERS ? (const char*)g_shared->shaderPaths[pass.shader] : "?";
			const char* nm = strrchr(sp, '\\');
			char one[160];
			sprintf_s(one, " %s%.40s (%ux%u groups, %u images, %.3f ms)", p ? "," : "", nm ? nm + 1 : sp, pass.groupsX, pass.groupsY, pass.imageCount,
				p < passMs.size() ? passMs[p] : -1.0f);
			passes += one;
		}
		Log("capture of frame %llu: %u images, %u geometries (%u without data), %u instances, %u passes:%s; %llu MB -> %ls (writing)",
			(unsigned long long)frameNumber, c.header.imageCount, c.header.geometryCount, c.header.noDataGeometries, c.header.instanceCount,
			c.header.passCount, passes.c_str(), (unsigned long long)(file->size() >> 20), path.c_str());
		std::thread([file, path]() {
			FILE* out = nullptr;
			bool ok = false;
			if (_wfopen_s(&out, path.c_str(), L"wb") == 0 && out) { ok = fwrite(file->data(), 1, file->size(), out) == file->size(); ok = fclose(out) == 0 && ok; }
			Status("capture %ls: %s (%llu MB)", path.c_str(), ok ? "written" : "FAILED to write", (unsigned long long)(file->size() >> 20));
			delete file;
		}).detach();
		c.written++;
		if (c.spec.count > 1) c.spec.count--;
		else c.spec.armed = false;
	}

	// UNOFFICIAL 2026-11-10 --wait cpu ([Main.Main.RayTracing] HelperWait 1; as NvrDlssHelper's since 2026-10-30): the helper waits on the CPU
	// until the game's "inputs ready" reaches the frame, then submits with no semaphore wait in the submission. Measured on an L4: the game's
	// GPU sat 4.6-7.9 ms a frame in the round trip beyond the helper's own work (builds + passes), in every mode, with the wait on the GPU.
	// UNOFFICIAL 2026-11-10: --gpu-priority high (as NvrDlssHelper's): the queue at global priority HIGH where the driver allows it and the process's
	// WDDM GPU scheduling class HIGH. --measure (with --wait cpu): per frame, when the helper saw the game's inputs, when it had submitted, when
	// its GPU work began and ended (VK calibrated timestamps -> the QPC clock) and when it saw its own "output ready": a log line every 300 frames.
	bool WaitSlot(Helper& h, Slot& s, HANDLE parent) {
		if (!s.frame) return true;
		VkSemaphoreWaitInfo wait = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO };
		wait.semaphoreCount = 1;
		wait.pSemaphores = &h.outputReady;
		wait.pValues = &s.frame;
		for (;;) {
			VkResult r = vkWaitSemaphores(h.vk.device, &wait, 250ull * 1000 * 1000);
			if (r == VK_SUCCESS) break;
			if (r != VK_TIMEOUT) { Status("Vulkan: waiting for an earlier frame failed: %s", VkResultName(r)); return false; }
			if (WaitForSingleObject(parent, 0) == WAIT_OBJECT_0 || g_shared->quit) return false;
		}
		if (h.queries) {
			const uint32_t slot = (uint32_t)(&s - h.slots);
			uint64_t stamps[kQueriesPerSlot] = {};
			if (vkGetQueryPoolResults(h.vk.device, h.queries, slot * kQueriesPerSlot, kQueriesPerSlot, sizeof(stamps), stamps, sizeof(uint64_t),
				VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
				const uint64_t mask = h.vk.timestampBits >= 64 ? ~0ull : ((1ull << h.vk.timestampBits) - 1);
				auto us = [&](uint32_t a, uint32_t b) { return (uint64_t)((double)((stamps[b] - stamps[a]) & mask) * h.vk.properties.limits.timestampPeriod / 1000.0); };
				const uint64_t total = us(0, 3);
				if (g_measure && g_calibratedExt && !h.getCalibrated)
					h.getCalibrated = (VkResult (VKAPI_PTR*)(VkDevice, uint32_t, const VkCalibratedTimestampInfoEXT*, uint64_t*, uint64_t*))vkGetDeviceProcAddr(h.vk.device, "vkGetCalibratedTimestampsEXT");
				if (g_measure && h.getCalibrated && s.tWake && s.tSubmit && s.tOutSeen) {	// (--measure) this slot's frame on the QPC clock
					VkCalibratedTimestampInfoEXT info[2] = { { VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_EXT, nullptr, VK_TIME_DOMAIN_DEVICE_EXT },
						{ VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_EXT, nullptr, VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_EXT } };
					uint64_t now[2] = {}, deviation = 0;
					LARGE_INTEGER f; QueryPerformanceFrequency(&f);
					if (h.getCalibrated(h.vk.device, 2, info, now, &deviation) == VK_SUCCESS) {
						const double nsPerTick = h.vk.properties.limits.timestampPeriod, qpcMs = 1000.0 / (double)f.QuadPart;
						auto agoMs = [&](uint32_t k) { return (double)((now[0] - stamps[k]) & mask) * nsPerTick / 1e6; };	// how long before 'now' stamp k was
						const double nowMs = (double)(int64_t)now[1] * qpcMs;
						const double startMs = nowMs - agoMs(0), endMs = nowMs - agoMs(3);
						const double a = (double)(s.tSubmit - s.tWake) * qpcMs, b = startMs - (double)s.tSubmit * qpcMs, c = endMs - startMs, d = (double)s.tOutSeen * qpcMs - endMs;
						h.mWakeToSubmit += a; h.mSubmitToStart += b; h.mWork += c; h.mEndToSeen += d; h.mCount++;
						if (s.tFenceSeen) { const double e = (double)s.tFenceSeen * qpcMs - endMs; h.mEndToFence += e; h.mEndToFenceMax = std::max(h.mEndToFenceMax, e); }
						h.mSubmitToStartMax = std::max(h.mSubmitToStartMax, b); h.mEndToSeenMax = std::max(h.mEndToSeenMax, d);
						if (h.mCount >= 300) {
							Log("measure (300 frames, ms): %s -> submitted %.3f | submitted -> GPU work began %.3f (max %.3f) | GPU work %.3f | GPU work ended -> own output seen %.3f (max %.3f), -> its fence seen %.3f (max %.3f); wait %s; signal %s; calibration deviation %llu ns",
								g_cpuWait ? "inputs seen" : "frame taken up (inputs not seen: the wait is on the GPU, inside 'submitted -> GPU work began')", h.mWakeToSubmit / h.mCount, h.mSubmitToStart / h.mCount, h.mSubmitToStartMax, h.mWork / h.mCount, h.mEndToSeen / h.mCount, h.mEndToSeenMax, h.mEndToFence / h.mCount, h.mEndToFenceMax, g_cpuWait ? "cpu" : "gpu", g_cpuSignal ? "cpu (after the fence)" : "gpu", (unsigned long long)deviation);
							h.mWakeToSubmit = h.mSubmitToStart = h.mWork = h.mEndToSeen = h.mSubmitToStartMax = h.mEndToSeenMax = h.mEndToFence = h.mEndToFenceMax = 0; h.mCount = 0;
						}
					}
				}
				h.gpuUs[h.gpuCount++ % 64] = total;
				g_shared->gpuTimeUsLast = (uint32_t)total;
				g_shared->gpuTimeUsAvg = Average(h.gpuUs, h.gpuCount);
				if (s.measured[0]) { h.buildUs[h.buildCount++ % 64] = us(0, 1); g_shared->buildUsAvg = Average(h.buildUs, h.buildCount); }
				if (s.measured[1]) { h.sceneUs[h.sceneCount++ % 64] = us(1, 2); g_shared->sceneUsAvg = Average(h.sceneUs, h.sceneCount); }
				if (s.measured[2]) { h.traceUs[h.traceCount++ % 64] = us(2, 3); g_shared->traceUsAvg = Average(h.traceUs, h.traceCount); }
				for (uint32_t p = 0; p < s.passesStamped && p < NVR_RT_MAX_PASSES; p++) {
					const uint32_t shader = s.passShaders[p];
					if (shader >= NVR_RT_MAX_SHADERS) continue;
					h.passUs[shader] += us(p == 0 ? 2 : 4 + p - 1, 4 + p);
					h.passRuns[shader]++;
				}
			}
		}
		if (h.guardResult.mapped) {
			uint32_t* counts = (uint32_t*)h.guardResult.mapped + (&s - h.slots) * 2;
			if (counts[0]) {
				h.staleFrames++;
				if (!h.toldStale) {
					h.toldStale = true;
					Status("the arena held an earlier flush's data in frame %llu (%u indices): its new geometry was built empty instead of from stale "
						"indices. The d3d9.dll orders its copy wrongly: use the NVR DXVK fork with 1.8-rt-seq (patch 0034) or later. Logged once.",
						(unsigned long long)s.frame, counts[0]);
				}
			}
			if (counts[1]) {
				h.rangeFrames++;
				if (!h.toldRange) {
					h.toldRange = true;
					Status("frame %llu: %u triangle indices past their geometry's vertex count were set to 0 before the build (logged once)",
						(unsigned long long)s.frame, counts[1]);
				}
			}
			counts[0] = counts[1] = 0;
		}
		if (h.compactQueries && !s.compactAsked.empty()) {
			const uint32_t slot = (uint32_t)(&s - h.slots);
			std::vector<uint64_t> sizes(s.compactAsked.size());
			if (vkGetQueryPoolResults(h.vk.device, h.compactQueries, slot * kCompactPerSlot, (uint32_t)sizes.size(), sizes.size() * sizeof(uint64_t),
				sizes.data(), sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
				for (size_t i = 0; i < sizes.size(); i++)
					if (sizes[i]) h.compactReady.push_back({ s.compactAsked[i].first, s.compactAsked[i].second, sizes[i] });
			s.compactAsked.clear();
		}
		if (h.probeSlot == (int)(&s - h.slots) && h.probe.mapped) {
			for (uint32_t k = 0; k < h.probeCount; k++) {
				const float* v = (const float*)((const uint8_t*)h.probe.mapped + k * 4096);
				const uint32_t* t = (const uint32_t*)((const uint8_t*)h.probe.mapped + k * 4096 + 3072);
				const uint32_t n = std::min<uint32_t>(h.probeVertices[k], 256);
				float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
				uint32_t bad = 0, maxIndex = 0;
				for (uint32_t i = 0; i < n; i++) for (int a = 0; a < 3; a++) {
					const float x = v[3 * i + a];
					if (!(x == x) || fabsf(x) > 1e7f) bad++;
					lo[a] = std::min(lo[a], x); hi[a] = std::max(hi[a], x);
				}
				for (uint32_t i = 0; i < std::min<uint32_t>(3 * h.probeTriangles[k], 256); i++) maxIndex = std::max(maxIndex, t[i]);
				const float* m = h.probeTransform[k];
				Log("probe geometry %u: %u vertices, %u triangles; first %.1f %.1f %.1f / %.1f %.1f %.1f; bounds (first %u) %.1f %.1f %.1f .. %.1f %.1f %.1f, %u bad; "
					"indices %u %u %u %u %u %u (max %u); transform [%.3f %.3f %.3f %.1f | %.3f %.3f %.3f %.1f | %.3f %.3f %.3f %.1f]",
					h.probeIds[k], h.probeVertices[k], h.probeTriangles[k], v[0], v[1], v[2], v[3], v[4], v[5], n, lo[0], lo[1], lo[2], hi[0], hi[1], hi[2], bad,
					t[0], t[1], t[2], t[3], t[4], t[5], maxIndex, m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9], m[10], m[11]);
			}
			h.probeSlot = -1;
		}
		return true;
	}

#include "NvrRtShadowDenoise.inl"	// UNOFFICIAL 2026-11-07 the RT shadow denoiser module (docs/next/RT-DENOISER.md)
#include "NvrRtDisplace.inl"	// UNOFFICIAL 2026-11-07 (protocol 8, rtgap-tessblas) displaced copies of the land / parallax objects
#include "NvrRtOmm.inl"	// UNOFFICIAL 2026-11-07 (ptaaa-omm, protocol 9) opacity micromaps for alpha-tested geometry

	bool ShaderUsesScratch(Helper& h, uint32_t shader) {
		if (shader >= NVR_RT_MAX_SHADERS) return false;
		if (h.shaderUsesScratch.size() <= shader) h.shaderUsesScratch.resize(shader + 1, -1);
		if (h.shaderUsesScratch[shader] >= 0) return h.shaderUsesScratch[shader] != 0;
		char raw[260] = {};
		memcpy(raw, g_shared->shaderPaths[shader], sizeof(raw));
		raw[sizeof(raw) - 1] = 0;
		const char* base = raw;
		for (const char* p = raw; *p; p++) if (*p == '\\' || *p == '/') base = p + 1;
		std::string name;
		for (const char* p = base; *p; p++) name.push_back((*p >= 'A' && *p <= 'Z') ? (char)(*p + 32) : *p);
		const bool uses = name.rfind("rtpathtrace", 0) == 0 || name.rfind("rtemissivebuild", 0) == 0 || name.rfind("rtemissivetree", 0) == 0;
		h.shaderUsesScratch[shader] = uses ? 1 : 0;
		return uses;
	}

	// Records this frame's work into s.cmd (open). False: something could not be recorded (logged); the caller still submits.
	bool RecordFrame(Helper& h, Slot& s, uint64_t frameNumber) {
		const NvrRtFrame& f = h.frame;
		const uint32_t slot = (uint32_t)(&s - h.slots);
		VkCommandBuffer cmd = s.cmd;
		s.measured[0] = s.measured[1] = s.measured[2] = false;
		s.passesStamped = 0;
		FullBarrier(cmd);	// the previous frame's builds / passes and the game's writes (the semaphore makes them visible)
		RealTex::Record(h, slot, cmd, frameNumber);	// (2026-11-07, protocol 7) new textures copied in, the slot table for this frame

		// 0. compaction (NVR_RT_OP_FLAG_COMPACT): the structures whose compacted size came back are copied into one of that size; the
		//    old one is freed once this frame is done (its data words stay with the geometry). Rebuilt or released since: skipped.
		bool compactedNow = false;
		for (const CompactReady& c : h.compactReady) {
			auto it = h.geometries.find(c.id);
			if (it == h.geometries.end() || it->second.as != c.as || it->second.compacted || c.size >= it->second.size) continue;
			Geometry& geo = it->second;
			Geometry fresh = geo;
			if (!h.structures.Allocate(h.vk, c.size, fresh.block, fresh.offset)) break;
			fresh.size = c.size;
			VkAccelerationStructureCreateInfoKHR info = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR };
			info.buffer = h.structures.blocks[fresh.block].buffer.buffer;
			info.offset = fresh.offset;
			info.size = fresh.size;
			info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
			if (h.vk.createAs(h.vk.device, &info, nullptr, &fresh.as) != VK_SUCCESS) { h.structures.Free(h.vk, fresh.block, fresh.offset, fresh.size); continue; }
			VkCopyAccelerationStructureInfoKHR copy = { VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_INFO_KHR };
			copy.src = geo.as;
			copy.dst = fresh.as;
			copy.mode = VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR;
			h.vk.cmdCopyAs(cmd, &copy);
			VkAccelerationStructureDeviceAddressInfoKHR addressInfo = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR };
			addressInfo.accelerationStructure = fresh.as;
			fresh.address = h.vk.asAddress(h.vk.device, &addressInfo);
			fresh.compacted = true;
			Geometry old = geo;
			old.vertexOffset = NVR_RT_NO_DATA;	// the data words move to the compacted one
			old.dataWords = 0;
			h.pendingFrees.push_back({ frameNumber, old });
			h.compactedCount++;
			h.compactedBefore += geo.size;
			h.compactedAfter += fresh.size;
			geo = fresh;
			compactedNow = true;
		}
		h.compactReady.clear();
		if (compactedNow) FullBarrier(cmd);

		// 1. new geometry: the arena's rows into the staging buffer, then every build in one call
		std::vector<VkAccelerationStructureBuildGeometryInfoKHR> infos;
		std::vector<VkAccelerationStructureGeometryKHR> geoms;
		std::vector<VkAccelerationStructureBuildRangeInfoKHR> ranges;
		std::vector<uint32_t> builtIds;
		const SharedImage& arena = h.images[NVR_RT_ARENA_IMAGE];
		uint32_t builds = 0;
		uint32_t dataOps = 0;	// (2026-11-07, protocol 8) DATA ops read the arena too
		for (uint32_t i = 0; i < f.opCount; i++) { if (f.ops[i].op == NVR_RT_OP_BUILD) builds++; else if (f.ops[i].op == NVR_RT_OP_DATA) dataOps++; }
		const bool sequence = (f.arenaTexels & NVR_RT_ARENA_SEQUENCE) != 0;
		const uint32_t arenaTexels = f.arenaTexels & ~NVR_RT_ARENA_SEQUENCE;
		if ((builds || dataOps) && arenaTexels) {
			const uint64_t capacity = (uint64_t)arena.width * arena.height;
			const uint32_t rows = (uint32_t)std::min<uint64_t>((arenaTexels + (sequence ? 1u : 0u) + arena.width - 1) / arena.width, arena.height);
			VkBufferImageCopy copy = {};
			copy.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
			copy.imageExtent = { arena.width, rows, 1 };
			vkCmdCopyImageToBuffer(cmd, arena.image, VK_IMAGE_LAYOUT_GENERAL, h.staging.buffer, 1, &copy);
			FullBarrier(cmd);
			if (h.guardPipeline && h.guardResult.buffer) {
				struct { uint64_t staging, result; uint32_t first, count, vertices, check, seqTexel, seq; } push = {};
				push.staging = h.staging.address;
				push.result = h.guardResult.address + (uint64_t)slot * 8;
				push.check = sequence ? 1u : 0u;
				push.seqTexel = arenaTexels;
				push.seq = NvrRtSequenceOf(f.frame);
				vkCmdFillBuffer(cmd, h.guardResult.buffer, (VkDeviceSize)slot * 8, 8, 0);
				FullBarrier(cmd);
				vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, h.guardPipeline);
				for (uint32_t i = 0; i < f.opCount; i++) {
					const NvrRtGeometryOp& op = f.ops[i];
					if (op.op != NVR_RT_OP_BUILD || !op.vertexCount || !op.triangleCount) continue;
					if ((uint64_t)op.arenaTexel + 3ull * ((uint64_t)op.vertexCount + op.triangleCount) > std::min<uint64_t>(capacity, arenaTexels)) continue;
					push.first = op.arenaTexel + 3u * op.vertexCount;
					push.count = 3u * op.triangleCount;
					push.vertices = op.vertexCount;
					vkCmdPushConstants(cmd, h.guardLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
					vkCmdDispatch(cmd, (push.count + 63u) / 64u, 1u, 1u);
				}
				FullBarrier(cmd);
			}

			geoms.reserve(builds);
			infos.reserve(builds);
			ranges.reserve(builds);
			VkDeviceSize scratchTotal = 0;
			std::vector<VkDeviceSize> scratchOffsets;
			std::vector<VkBufferCopy> dataCopies;
			const VkDeviceSize align = h.vk.asProperties.minAccelerationStructureScratchOffsetAlignment;
			// (2026-11-06, the NVIDIA device-lost crashes) one build per geometry id a frame: the game can send the same id twice in a
			// frame (an actor partition met twice), and both then went into the one vkCmdBuildAccelerationStructuresKHR call with the same
			// destination (a full build and a refit of it, or two refits): VUID-...-dstAccelerationStructure-03698, found by the Khronos
			// validation layer (NvrRtHelper.validate). AMD's builder survived it; NVIDIA's lost the device. Only the LAST op for an id is
			// built (the newest pose / data); the earlier ones are skipped (counted in h.duplicateBuilds, logged every 600 frames).
			std::unordered_map<uint32_t, uint32_t> lastBuildOf;
			std::vector<uint32_t> normalsNow;	// (2026-11-07 perf-reflfix) geometries whose smooth normals are made this frame (RtNormals.comp)
			for (uint32_t i = 0; i < f.opCount; i++)
				if (f.ops[i].op == NVR_RT_OP_BUILD && f.ops[i].id) lastBuildOf[f.ops[i].id] = i;
			for (uint32_t i = 0; i < f.opCount; i++) {
				const NvrRtGeometryOp& op = f.ops[i];
				if (op.op != NVR_RT_OP_BUILD) continue;
				if (op.id) { auto last = lastBuildOf.find(op.id); if (last != lastBuildOf.end() && last->second != i) { h.duplicateBuilds++; continue; } }
				const bool uv = (op.flags & NVR_RT_OP_FLAG_TEXCOORDS) != 0;
				const uint64_t texels = 3ull * ((uint64_t)op.vertexCount + op.triangleCount) + (uv ? 2ull * op.vertexCount : 0ull);
				if (!op.id || !op.vertexCount || !op.triangleCount || (uint64_t)op.arenaTexel + texels > std::min<uint64_t>(capacity, arenaTexels) ||
					op.triangleCount > h.vk.asProperties.maxPrimitiveCount) {
					g_shared->failedOps++;
					Log("geometry %u refused (%u vertices, %u triangles at texel %u, arena %u texels)", op.id, op.vertexCount, op.triangleCount, op.arenaTexel, arenaTexels);
					continue;
				}
				const bool dynamic = (op.flags & NVR_RT_OP_FLAG_DYNAMIC) != 0;
				auto existing = h.geometries.find(op.id);
				// Actors: the same partition again (same counts) is refit in place (UPDATE: far cheaper than a build; the topology is the
				// same, only the posed positions move). Anything else is rebuilt under the same id: the old one goes.
				// ... and only when it keeps its texcoords the same (a partition first built before its texture had an atlas slot comes
				// back with texcoords: a refit would keep the old data without them; rtsun-25: textured actors stayed grey)
				const bool refit = dynamic && !(op.flags & NVR_RT_OP_FLAG_REBUILD) && existing != h.geometries.end() && existing->second.dynamic &&
					existing->second.vertices == op.vertexCount && existing->second.triangles == op.triangleCount &&
					(existing->second.uvOffset != NVR_RT_NO_DATA) == ((op.flags & NVR_RT_OP_FLAG_TEXCOORDS) != 0);
				if (!refit) ReleaseGeometry(h, op.id, frameNumber);
				VkAccelerationStructureGeometryKHR g = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR };
				g.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
				g.flags = (op.flags & NVR_RT_OP_FLAG_ALPHA) ? 0u : VK_GEOMETRY_OPAQUE_BIT_KHR;	// alpha-tested: the rays see the candidates
				g.geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
				g.geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
				g.geometry.triangles.vertexData.deviceAddress = h.staging.address + (VkDeviceSize)op.arenaTexel * 4;
				g.geometry.triangles.vertexStride = 12;
				g.geometry.triangles.maxVertex = op.vertexCount - 1;
				g.geometry.triangles.indexType = VK_INDEX_TYPE_UINT32;
				g.geometry.triangles.indexData.deviceAddress = h.staging.address + ((VkDeviceSize)op.arenaTexel + 3ull * op.vertexCount) * 4;
				VkAccelerationStructureBuildGeometryInfoKHR b = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR };
				b.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
				b.flags = dynamic ? (VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR | VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR)
					: VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;	// actors: posed every frame, refit after the first build
				const bool compact = !dynamic && (op.flags & NVR_RT_OP_FLAG_COMPACT) && h.compactQueries && s.compactAsked.size() < kCompactPerSlot;
				if (compact) b.flags |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR;
				b.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
				b.geometryCount = 1;
				b.pGeometries = &g;
				VkAccelerationStructureBuildSizesInfoKHR sizes = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR };
				h.vk.buildSizes(h.vk.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &b, &op.triangleCount, &sizes);
				if (refit) {
					Geometry& old = existing->second;
					b.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR;
					b.srcAccelerationStructure = old.as;
					b.dstAccelerationStructure = old.as;
					if (old.vertexOffset != NVR_RT_NO_DATA)	// the posed positions for the shaders too (the triangle list is the same)
						dataCopies.push_back({ (VkDeviceSize)op.arenaTexel * 4, (VkDeviceSize)old.vertexOffset * 4, (VkDeviceSize)op.vertexCount * 12 });
					if (old.normalWords) normalsNow.push_back(op.id);	// (2026-11-07 perf-reflfix) its normals from the new pose

					geoms.push_back(g);
					infos.push_back(b);
					ranges.push_back({ op.triangleCount, 0, 0, 0 });
					scratchOffsets.push_back(scratchTotal);
					scratchTotal += AlignUp(sizes.updateScratchSize, align);
					h.refits++;
					continue;
				}
				if (dynamic) h.fullBuilds++;
				Geometry geo;
				geo.vertices = op.vertexCount;
				geo.dynamic = dynamic;
				geo.opFlags = op.flags;
				geo.size = sizes.accelerationStructureSize;
				geo.triangles = op.triangleCount;
				if (!h.structures.Allocate(h.vk, geo.size, geo.block, geo.offset)) { g_shared->failedOps++; continue; }
				VkAccelerationStructureCreateInfoKHR info = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR };
				info.buffer = h.structures.blocks[geo.block].buffer.buffer;
				info.offset = geo.offset;
				info.size = geo.size;
				info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
				if (h.vk.createAs(h.vk.device, &info, nullptr, &geo.as) != VK_SUCCESS) {
					h.structures.Free(h.vk, geo.block, geo.offset, geo.size);
					g_shared->failedOps++;
					continue;
				}
				VkAccelerationStructureDeviceAddressInfoKHR addressInfo = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR };
				addressInfo.accelerationStructure = geo.as;
				geo.address = h.vk.asAddress(h.vk.device, &addressInfo);
				// its positions and triangle list kept for the shaders (binding 11), when there is room
				// (2026-11-07 perf-reflfix) with a word a vertex before them for its smooth normals (RtNormals.comp; without room for those:
				// the data alone, flat normals as before)
				geo.dataWords = (uint32_t)texels;
				geo.normalWords = h.normalsPipeline ? op.vertexCount : 0u;
				uint32_t base = h.dataWords.Allocate(geo.dataWords + geo.normalWords);
				if (base == NVR_RT_NO_DATA && geo.normalWords) { geo.normalWords = 0; base = h.dataWords.Allocate(geo.dataWords); }
				geo.vertexOffset = base == NVR_RT_NO_DATA ? NVR_RT_NO_DATA : base + geo.normalWords;
				if (geo.vertexOffset == NVR_RT_NO_DATA) geo.normalWords = 0;
				if (geo.normalWords) normalsNow.push_back(op.id);
				if (geo.vertexOffset != NVR_RT_NO_DATA) {
					geo.indexOffset = geo.vertexOffset + 3u * op.vertexCount;
					if (uv) geo.uvOffset = geo.indexOffset + 3u * op.triangleCount;
					dataCopies.push_back({ (VkDeviceSize)op.arenaTexel * 4, (VkDeviceSize)geo.vertexOffset * 4, (VkDeviceSize)texels * 4 });
				}
				else geo.dataWords = 0;
				h.geometries[op.id] = geo;
				h.triangles += geo.triangles;
				if (compact) s.compactAsked.push_back({ op.id, geo.as });
				geoms.push_back(g);
				b.dstAccelerationStructure = geo.as;
				infos.push_back(b);
				ranges.push_back({ op.triangleCount, 0, 0, 0 });
				scratchOffsets.push_back(scratchTotal);
				scratchTotal += AlignUp(sizes.buildScratchSize, align);
			}
			if (!infos.empty()) {
				if (!EnsureScratch(h, std::max(scratchTotal, h.tlasScratch))) return false;
				const uint64_t base = AlignUp(h.scratch.address, align);
				std::vector<const VkAccelerationStructureBuildRangeInfoKHR*> rangePointers(infos.size());
				for (size_t i = 0; i < infos.size(); i++) {
					infos[i].pGeometries = &geoms[i];
					infos[i].scratchData.deviceAddress = base + scratchOffsets[i];
					rangePointers[i] = &ranges[i];
				}
				h.vk.cmdBuildAs(cmd, (uint32_t)infos.size(), infos.data(), rangePointers.data());
				if (!dataCopies.empty()) vkCmdCopyBuffer(cmd, h.staging.buffer, h.geometryData.buffer, (uint32_t)dataCopies.size(), dataCopies.data());
				if (!h.probeDone && h.probe.buffer) {
					for (uint32_t i = 0; i < f.opCount && h.probeCount < 3; i++) {
						const NvrRtGeometryOp& op = f.ops[i];
						if (op.op != NVR_RT_OP_BUILD || h.geometries.find(op.id) == h.geometries.end()) continue;
						const uint32_t k = h.probeCount++;
						h.probeIds[k] = op.id; h.probeVertices[k] = op.vertexCount; h.probeTriangles[k] = op.triangleCount;
						VkBufferCopy c[2] = {
							{ (VkDeviceSize)op.arenaTexel * 4, (VkDeviceSize)k * 4096, std::min<VkDeviceSize>(3ull * op.vertexCount, 768) * 4 },
							{ ((VkDeviceSize)op.arenaTexel + 3ull * op.vertexCount) * 4, (VkDeviceSize)k * 4096 + 3072, std::min<VkDeviceSize>(3ull * op.triangleCount, 256) * 4 } };
						vkCmdCopyBuffer(cmd, h.staging.buffer, h.probe.buffer, 2, c);
					}
					h.probeSlot = (int)slot;
					h.probeDone = true;
				}
				FullBarrier(cmd);
				if (!s.compactAsked.empty()) {	// the compacted sizes, read back once this frame is done (WaitSlot)
					std::vector<VkAccelerationStructureKHR> asked;
					for (const auto& a : s.compactAsked) asked.push_back(a.second);
					vkCmdResetQueryPool(cmd, h.compactQueries, slot * kCompactPerSlot, (uint32_t)asked.size());
					h.vk.cmdWriteAsProperties(cmd, (uint32_t)asked.size(), asked.data(), VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR,
						h.compactQueries, slot * kCompactPerSlot);
				}
				s.measured[0] = true;
			}
			// (2026-11-07 perf-reflfix) the smooth vertex normals of the geometry built / posed this frame (and of those still waiting)
			MakeNormals(h, cmd, normalsNow, frameNumber);
			// (2026-11-07, protocol 8) DATA ops: vertex attributes kept for the displacement (NvrRtDisplace.inl), no structure
			if (dataOps) {
				std::vector<VkBufferCopy> dataOnly;
				for (uint32_t i = 0; i < f.opCount; i++)
					if (f.ops[i].op == NVR_RT_OP_DATA) Displace::StageData(h, f.ops[i], capacity, arenaTexels, dataOnly);
				if (!dataOnly.empty()) {
					vkCmdCopyBuffer(cmd, h.staging.buffer, h.geometryData.buffer, (uint32_t)dataOnly.size(), dataOnly.data());
					FullBarrier(cmd);
					s.measured[0] = true;
				}
			}
		}
		for (uint32_t i = 0; i < f.opCount; i++)
			if (f.ops[i].op == NVR_RT_OP_RELEASE) { ReleaseGeometry(h, f.ops[i].id, frameNumber); Displace::Release(h, f.ops[i].id, frameNumber); }
		// (2026-11-07, protocol 8) the displaced copies: new ones built, stale ones redone and refit (before the scene, which uses them)
		Displace::Run(h, slot, cmd, frameNumber);
		// (2026-11-07 ptaaa-omm, protocol 9) opacity micromaps: earlier checks collected, new ones built and checked (before the scene)
		Omm::Run(h, slot, cmd, frameNumber);
		if (h.queries) vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, h.queries, slot * kQueriesPerSlot + 1);

		// 2. the scene from this frame's instances
		VkAccelerationStructureInstanceKHR* out = (VkAccelerationStructureInstanceKHR*)s.instances.mapped;
		NvrRtInstanceRecord* records = (NvrRtInstanceRecord*)s.records.mapped;
		uint32_t count = 0;
		bool tlasSame = h.lastTlasValid && f.opCount == 0 && !s.measured[0];
		const size_t prevTlasCount = h.lastTlasInstances.size();
		h.currTlasInstances.clear();
		h.currTlasInstances.reserve(std::min<uint32_t>(f.instanceCount, NVR_RT_MAX_INSTANCES));
		for (uint32_t i = 0; i < std::min<uint32_t>(f.instanceCount, NVR_RT_MAX_INSTANCES); i++) {
			const NvrRtInstance& in = f.instances[i];
			auto it = h.geometries.find(in.geometryId);
			if (it == h.geometries.end()) continue;
			// (2026-11-07, protocol 8) a displaced instance is traced through its copy (positions, triangles, texcoords and structure)
			const Geometry* displaced = Displace::CopyFor(in);
			const Geometry& geo = displaced ? *displaced : it->second;
			// (2026-11-07 ptaaa-omm) an alpha-tested instance whose micromap structure is ready and checked is traced through it: the same
			// triangles (its record keeps the geometry's words), the known-solid micro-triangles resolved by the hardware
			const Geometry* omm = displaced ? nullptr : Omm::VariantFor(h, in, f.records[i]);
			// Build record & TLAS instance in CPU registers to avoid uncached write-combined readbacks from mapped GPU memory
			NvrRtInstanceRecord r = f.records[i];
			r.geometryId = in.geometryId;
			r.vertexOffset = geo.vertexOffset;
			r.indexOffset = geo.indexOffset;
			// (2026-11-07 perf-reflfix) its smooth vertex normals are ready (just before its positions: RtHit.glsl rtHitSmoothNormal)
			if (geo.normalWords && geo.normalsReady && geo.vertexOffset != NVR_RT_NO_DATA) r.geometryId |= NVR_RT_RECORD_GEO_NORMALS;
			if (r.flags & NVR_RT_RECORD_ALPHA_TESTED) {
				if (geo.uvOffset == NVR_RT_NO_DATA) continue;	// no texcoords (no room in the data): it would block as a solid quad
				memcpy(&r.albedo[3], &geo.uvOffset, 4);
			}
			else if (r.flags & NVR_RT_RECORD_TEXTURED) {	// hit textures: the texcoords' offset, or no texture when there was no room
				if (geo.uvOffset == NVR_RT_NO_DATA) r.flags &= ~NVR_RT_RECORD_TEXTURED;
				else memcpy(&r.albedo[3], &geo.uvOffset, 4);
			}
			VkAccelerationStructureInstanceKHR o = {};
			memcpy(&o.transform, in.transform, sizeof(o.transform));
			o.instanceCustomIndex = in.customIndex & 0xFFFFFF;
			o.mask = in.mask & 0xFF;
			o.instanceShaderBindingTableRecordOffset = 0;
			o.flags = in.flags & 0xFF;
			o.accelerationStructureReference = omm ? omm->address : geo.address;
			if (tlasSame && (count >= prevTlasCount || memcmp(&o, &h.lastTlasInstances[count], sizeof(o)) != 0))
				tlasSame = false;
			h.currTlasInstances.push_back(o);
			records[count] = r;
			out[count] = o;
			count++;
		}
		if (tlasSame && count != prevTlasCount) tlasSame = false;
		g_shared->lastInstances = count;
		g_shared->ommInstances = Omm::g_omm.instances;
		if (h.probeSlot == (int)slot)
			for (uint32_t k = 0; k < h.probeCount; k++)
				for (uint32_t i = 0; i < std::min<uint32_t>(f.instanceCount, NVR_RT_MAX_INSTANCES); i++)
					if (f.instances[i].geometryId == h.probeIds[k]) { memcpy(h.probeTransform[k], f.instances[i].transform, 48); break; }
		if (tlasSame && !h.capture.active) {
			h.tlasSkipped++;
		} else {
			h.lastTlasValid = false;
			if (!EnsureScratch(h, h.tlasScratch)) return false;
			VkAccelerationStructureGeometryKHR g = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR };
			g.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
			g.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
			g.geometry.instances.data.deviceAddress = s.instances.address;
			VkAccelerationStructureBuildGeometryInfoKHR b = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR };
			b.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
			b.flags = TlasBuildFlags();
			b.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
			b.dstAccelerationStructure = h.tlas;
			b.geometryCount = 1;
			b.pGeometries = &g;
			b.scratchData.deviceAddress = AlignUp(h.scratch.address, h.vk.asProperties.minAccelerationStructureScratchOffsetAlignment);
			VkAccelerationStructureBuildRangeInfoKHR range = { count, 0, 0, 0 };
			const VkAccelerationStructureBuildRangeInfoKHR* rangePointer = &range;
			h.vk.cmdBuildAs(cmd, 1, &b, &rangePointer);
			if (h.capture.active) FullBarrier(cmd);
			else {
				VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
				mb.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
				mb.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
				vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
			}
			h.lastTlasInstances.swap(h.currTlasInstances);
			h.lastTlasValid = true;
			s.measured[1] = true;
		}
		if (h.capture.active && !CaptureBefore(h, s, cmd, count)) h.capture.active = false;	// (2026-11-03) before stamp 2: not in the passes' times
		if (h.queries) vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, h.queries, slot * kQueriesPerSlot + 2);

		// 3. the passes
		if (!h.scratchCleared && h.scratchStore.buffer && f.passCount) {	// (2026-11-07) the scratch store starts at zero (the passes' "empty")
			vkCmdFillBuffer(cmd, h.scratchStore.buffer, 0, VK_WHOLE_SIZE, 0u);
			FullBarrier(cmd);
			h.scratchCleared = true;
		}
		uint64_t writtenImages = 0, readImages = 0;
		bool scratchWritten = false, scratchRead = false;
		bool largeWritten = false, largeRead = false, anyPassRan = false;
		auto syncIfNeeded = [&](uint64_t pRead, uint64_t pWrite, bool pLargeRead, bool pLargeWrite, bool usesScratch) {
			const bool needBarrier =
				((writtenImages & pRead) != 0) ||
				(((writtenImages | readImages) & pWrite) != 0) ||
				(pLargeRead && largeWritten) ||
				(pLargeWrite && (largeWritten || largeRead)) ||
				(usesScratch && (scratchWritten || scratchRead));
			if (needBarrier) {
				ComputeBarrier(cmd);
				writtenImages = 0;
				readImages = 0;
				scratchWritten = false;
				scratchRead = false;
				largeWritten = false;
				largeRead = false;
			}
		};
		auto markUsed = [&](uint64_t pRead, uint64_t pWrite, bool pLargeRead, bool pLargeWrite, bool usesScratch) {
			readImages |= pRead;
			writtenImages |= pWrite;
			largeRead = largeRead || pLargeRead;
			largeWritten = largeWritten || pLargeWrite;
			if (usesScratch) { scratchWritten = true; scratchRead = true; }
			anyPassRan = true;
		};
		for (uint32_t p = 0; p < std::min<uint32_t>(f.passCount, NVR_RT_MAX_PASSES); p++) {
			const NvrRtPass& pass = f.passes[p];
			const bool isDenoiser = ShadowDenoise::IsModulePass(h, pass.shader);
			VkPipeline pipeline = VK_NULL_HANDLE;
			if (!isDenoiser) {
				pipeline = Pipeline(h, pass.shader);
				if (!pipeline || pass.imageCount > NVR_RT_PASS_IMAGES_MAX) continue;
				bool imagesOk = true;
				for (uint32_t i = 0; i < pass.imageCount; i++) imagesOk = imagesOk && NvrRtPassImage(pass, i) < h.imageCount && h.images[NvrRtPassImage(pass, i)].view;
				if (!imagesOk) { Log("pass %u: an image index is not a shared image", p); continue; }
			}
			uint64_t pRead = 0, pWrite = 0;
			bool pLargeRead = false, pLargeWrite = false;
			const uint32_t trackImages = std::min<uint32_t>(pass.imageCount, NVR_RT_PASS_IMAGES_MAX);
			for (uint32_t i = 0; i < trackImages; i++) {
				const uint32_t idx = NvrRtPassImage(pass, i);
				const bool wr = ((pass.writeMask >> i) & 1u) != 0;
				if (idx < 64u) {
					const uint64_t bit = 1ull << idx;
					if (wr) pWrite |= bit; else pRead |= bit;
				} else {
					if (wr) pLargeWrite = true; else pLargeRead = true;
				}
			}
			pRead &= ~pWrite;
			const bool usesScratch = !isDenoiser && ShaderUsesScratch(h, pass.shader);
			// UNOFFICIAL 2026-11-07 the RT shadow denoiser (NvrRtShadowDenoise.inl): a pass of RtShadowDenoise.spv runs the module
			if (isDenoiser) {
				syncIfNeeded(pRead, pWrite, pLargeRead, pLargeWrite, false);
				if (!ShadowDenoise::Run(h, slot, cmd, p, pass)) continue;
				markUsed(pRead, pWrite, pLargeRead, pLargeWrite, false);
				s.measured[2] = true;
				if (h.queries && s.passesStamped < NVR_RT_MAX_PASSES) {
					vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, h.queries, slot * kQueriesPerSlot + 4 + s.passesStamped);
					s.passShaders[s.passesStamped++] = pass.shader;
				}
				continue;
			}
			syncIfNeeded(pRead, pWrite, pLargeRead, pLargeWrite, usesScratch);
			memcpy((uint8_t*)s.constants.mapped + (size_t)p * NVR_RT_PASS_CONSTANTS, pass.constants, std::min<uint32_t>(pass.constantsSize, NVR_RT_PASS_CONSTANTS));

			Slot::PassBindingSig& sig = s.passSigs[p];
			bool sigMatch = sig.valid && sig.tlas == h.tlas && sig.geoBuf == h.geometryData.buffer &&
				sig.scratchBuf == h.scratchStore.buffer && sig.imageCount == pass.imageCount;
			for (uint32_t i = 0; i < pass.imageCount && sigMatch; i++)
				if (sig.views[i] != h.images[NvrRtPassImage(pass, i)].view) sigMatch = false;
			if (!sigMatch) {
				VkWriteDescriptorSetAccelerationStructureKHR asWrite = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR };
				asWrite.accelerationStructureCount = 1;
				asWrite.pAccelerationStructures = &h.tlas;
				VkDescriptorBufferInfo ubo = { s.constants.buffer, (VkDeviceSize)p * NVR_RT_PASS_CONSTANTS, NVR_RT_PASS_CONSTANTS };
				VkDescriptorImageInfo imageInfos[NVR_RT_PASS_IMAGES_MAX] = {};
				VkWriteDescriptorSet writes[2 + NVR_RT_PASS_IMAGES_MAX + 3] = {};
				VkDescriptorBufferInfo recordInfo = { s.records.buffer, 0, VK_WHOLE_SIZE };
				VkDescriptorBufferInfo dataInfo = { h.geometryData.buffer, 0, VK_WHOLE_SIZE };
				VkDescriptorBufferInfo scratchInfo = { h.scratchStore.buffer, 0, VK_WHOLE_SIZE };	// (protocol 6)
				writes[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, &asWrite, s.sets[p], 0, 0, 1, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR };
				writes[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, s.sets[p], 1, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &ubo };
				for (uint32_t i = 0; i < pass.imageCount; i++) {
					VkImageView iv = h.images[NvrRtPassImage(pass, i)].view;
					imageInfos[i] = { VK_NULL_HANDLE, iv, VK_IMAGE_LAYOUT_GENERAL };
					writes[2 + i] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, s.sets[p], NvrRtPassBinding(i), 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &imageInfos[i] };
					sig.views[i] = iv;
				}
				writes[2 + pass.imageCount] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, s.sets[p], NVR_RT_BINDING_RECORDS, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &recordInfo };
				writes[3 + pass.imageCount] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, s.sets[p], NVR_RT_BINDING_GEOMETRY, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &dataInfo };
				writes[4 + pass.imageCount] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, s.sets[p], NVR_RT_BINDING_SCRATCH, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &scratchInfo };
				vkUpdateDescriptorSets(h.vk.device, 5 + pass.imageCount, writes, 0, nullptr);
				sig.valid = true;
				sig.tlas = h.tlas;
				sig.geoBuf = h.geometryData.buffer;
				sig.scratchBuf = h.scratchStore.buffer;
				sig.imageCount = pass.imageCount;
			}
			vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
			const VkDescriptorSet bound[2] = { s.sets[p], h.tex.sets[slot] };	// (protocol 7) set 1: real textures
			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, h.pipelineLayout, 0, 2, bound, 0, nullptr);
			vkCmdDispatch(cmd, std::max(1u, pass.groupsX), std::max(1u, pass.groupsY), std::max(1u, pass.groupsZ));
			markUsed(pRead, pWrite, pLargeRead, pLargeWrite, usesScratch);
			s.measured[2] = true;
			if (h.queries && s.passesStamped < NVR_RT_MAX_PASSES) {	// per-pass GPU time (reported by shader every 120 frames)
				vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, h.queries, slot * kQueriesPerSlot + 4 + s.passesStamped);
				s.passShaders[s.passesStamped++] = pass.shader;
			}
		}
		if (anyPassRan) FullBarrier(cmd);	// make all pass writes visible to CaptureAfter, D3D reads after signal, and next frame
		if (h.capture.active) CaptureAfter(h, cmd);	// (2026-11-03) what the passes wrote
		return true;
	}

	// One frame: GPU wait for inputsReady >= N, the work, signal outputReady = N. Always submits (even when the work could not be
	// recorded) so the game's GPU wait for N is released.
	bool ProcessFrame(Helper& h, uint64_t frameNumber, HANDLE parent) {
		LARGE_INTEGER taken = {};	// (2026-11-11 --measure) when the helper took the frame up: the first stamp when the wait is on the GPU
		if (g_measure) QueryPerformanceCounter(&taken);
		const NvrRtFrame& ring = g_shared->frames[frameNumber % NVR_RT_FRAME_RING];
		const bool intact = ring.frame == frameNumber;
		if (intact) {
			// Copy the record out (only as much as it uses), then tell NVR the slot is free again
			memcpy(&h.frame, &ring, offsetof(NvrRtFrame, ops));
			h.frame.opCount = std::min<uint32_t>(h.frame.opCount, NVR_RT_MAX_OPS);
			h.frame.instanceCount = std::min<uint32_t>(h.frame.instanceCount, NVR_RT_MAX_INSTANCES);
			h.frame.passCount = std::min<uint32_t>(h.frame.passCount, NVR_RT_MAX_PASSES);
			memcpy(h.frame.ops, ring.ops, sizeof(NvrRtGeometryOp) * h.frame.opCount);
			memcpy(h.frame.instances, ring.instances, sizeof(NvrRtInstance) * h.frame.instanceCount);
			memcpy(h.frame.records, ring.records, sizeof(NvrRtInstanceRecord) * h.frame.instanceCount);
			memcpy(h.frame.passes, ring.passes, sizeof(NvrRtPass) * h.frame.passCount);
			RealTex::CopyOut(h, frameNumber);	// (2026-11-07, protocol 7) the texture bytes too, before the region is free again
		} else {
			// NVR waits before reusing a slot, so this means NVR skipped the frame: nothing to do but release its wait
			memset(&h.frame, 0, offsetof(NvrRtFrame, ops));
			h.tex.bytes.clear();
			h.tex.offsets.clear();
		}
		MemoryBarrier();
		g_shared->consumedFrame = (int64_t)frameNumber;

		Slot& s = h.slots[frameNumber % kCmdRing];
		if (!WaitSlot(h, s, parent)) return false;
		ReleaseFinished(h);
		VkCommandBuffer cmd = s.cmd;
		vkResetCommandBuffer(cmd, 0);
		VkCommandBufferBeginInfo begin = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
		begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		VK_CHECK(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer");
		const uint32_t slot = (uint32_t)(frameNumber % kCmdRing);
		if (h.queries) {
			vkCmdResetQueryPool(cmd, h.queries, slot * kQueriesPerSlot, kQueriesPerSlot);
			vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, h.queries, slot * kQueriesPerSlot);
		}
		// UNOFFICIAL 2026-11-03 (claude/rt-replay): a capture asked for by a file dropped next to the exe (looked for every 60 frames)
		if (DevSwitches() && !h.capture.spec.armed && (frameNumber % 60) == 0) {
			const std::wstring trigger = g_exeDir + L"\\NvrRtHelper.capture";
			if (GetFileAttributesW(trigger.c_str()) != INVALID_FILE_ATTRIBUTES && ReadCaptureSpec(trigger, h.capture.spec)) DeleteFileW(trigger.c_str());
		}
		h.capture.active = intact && h.capture.spec.armed && CaptureThisFrame(h, frameNumber);
		if (intact && !RecordFrame(h, s, frameNumber)) {
			if (h.capture.active) { h.capture.active = false; DestroyBuffer(h.vk, h.capture.buffer); }	// (nothing of it was submitted)
			// Start over with an empty command buffer: the signal must still go out
			vkResetCommandBuffer(cmd, 0);
			VK_CHECK(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer");
			if (h.queries) {
				vkCmdResetQueryPool(cmd, h.queries, slot * kQueriesPerSlot, kQueriesPerSlot);
				vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, h.queries, slot * kQueriesPerSlot);
				vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, h.queries, slot * kQueriesPerSlot + 1);
				vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, h.queries, slot * kQueriesPerSlot + 2);
			}
			s.passesStamped = 0;
		} else if (!intact && h.queries) {
			vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, h.queries, slot * kQueriesPerSlot + 1);
			vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, h.queries, slot * kQueriesPerSlot + 2);
		}
		if (h.queries) {
			if (!intact) s.passesStamped = 0;
			// every timestamp of the slot is written each frame (an unwritten one would make the whole read-back fail)
			for (uint32_t p = s.passesStamped; p < NVR_RT_MAX_PASSES; p++)
				vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, h.queries, slot * kQueriesPerSlot + 4 + p);
			vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, h.queries, slot * kQueriesPerSlot + 3);
		}
		VK_CHECK(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");

		const uint64_t waitValue = frameNumber, signalValue = frameNumber;
		bool gpuWait = !g_cpuWait;
		if (g_cpuWait) {	// (--wait cpu) the game's inputs first, on the CPU; a failure or the game going away: this frame waits on the GPU as before
			VkSemaphoreWaitInfo wait = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO };
			wait.semaphoreCount = 1; wait.pSemaphores = &h.inputsReady; wait.pValues = &waitValue;
			for (;;) {
				const VkResult r = vkWaitSemaphores(h.vk.device, &wait, 250ull * 1000 * 1000);
				if (r == VK_SUCCESS) { LARGE_INTEGER q; QueryPerformanceCounter(&q); s.tWake = q.QuadPart; break; }
				if (r != VK_TIMEOUT) {
					Log("--wait cpu: waiting for the game's inputs failed (%s); the helper's submissions wait on the GPU from now on", VkResultName(r));
					g_cpuWait = false; gpuWait = true; break;
				}
				if ((g_parent && WaitForSingleObject(g_parent, 0) == WAIT_OBJECT_0) || g_shared->quit) { gpuWait = true; break; }
			}
		}
		// (2026-11-11 --measure) with the wait on the GPU the helper never sees the game's inputs: its first stamp is when it took the frame up.
		// Before, every stamp stayed 0 in that mode (only --wait cpu set tWake, and the block below ran only without the GPU wait), so WaitSlot's
		// test never passed and the "measure" line was never written.
		if (g_measure && gpuWait) s.tWake = taken.QuadPart;
		VkTimelineSemaphoreSubmitInfo timeline = { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO };
		timeline.waitSemaphoreValueCount = gpuWait ? 1 : 0;
		timeline.pWaitSemaphoreValues = gpuWait ? &waitValue : nullptr;
		// UNOFFICIAL 2026-11-10 --signal cpu (measured on an L4: the helper's own timeline semaphore became visible 2.3-2.9 ms, at most 4 ms,
		// after its GPU work had ended, with any timer resolution; a plain fence may be told sooner): the submission carries a FENCE and no
		// semaphore signal; the helper waits for the fence on the CPU and then signals "output ready" itself (vkSignalSemaphore).
		const bool wantFence = g_measure || (g_cpuSignal && !gpuWait);	// (2026-11-11: --measure in every wait mode; was (g_measure || g_cpuSignal) && !gpuWait)
		if (wantFence && !s.fence) { VkFenceCreateInfo fi = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO }; if (vkCreateFence(h.vk.device, &fi, nullptr, &s.fence) != VK_SUCCESS) s.fence = VK_NULL_HANDLE; }
		const bool useFence = wantFence && s.fence;
		if (useFence) vkResetFences(h.vk.device, 1, &s.fence);
		const bool cpuSignal = g_cpuSignal && useFence && !gpuWait;	// (--signal cpu needs --wait cpu, as before)
		timeline.signalSemaphoreValueCount = cpuSignal ? 0 : 1;
		timeline.pSignalSemaphoreValues = cpuSignal ? nullptr : &signalValue;
		const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
		VkSubmitInfo submit = { VK_STRUCTURE_TYPE_SUBMIT_INFO, &timeline };
		submit.waitSemaphoreCount = gpuWait ? 1 : 0;
		submit.pWaitSemaphores = gpuWait ? &h.inputsReady : nullptr;
		submit.pWaitDstStageMask = gpuWait ? &waitStage : nullptr;
		submit.commandBufferCount = 1;
		submit.pCommandBuffers = &cmd;
		submit.signalSemaphoreCount = cpuSignal ? 0 : 1;
		submit.pSignalSemaphores = cpuSignal ? nullptr : &h.outputReady;
		VK_CHECK(vkQueueSubmit(h.vk.queue, 1, &submit, useFence ? s.fence : VK_NULL_HANDLE), "vkQueueSubmit");
		s.tFenceSeen = 0;
		if (useFence) {
			LARGE_INTEGER q0; QueryPerformanceCounter(&q0); s.tSubmit = q0.QuadPart;
			VkResult fr = VK_TIMEOUT;
			for (int tries = 0; tries < 40 && fr == VK_TIMEOUT; tries++) {	// 10 s at most, the game's death or a quit ends it
				fr = vkWaitForFences(h.vk.device, 1, &s.fence, VK_TRUE, 250ull * 1000 * 1000);
				if (fr == VK_TIMEOUT && ((g_parent && WaitForSingleObject(g_parent, 0) == WAIT_OBJECT_0) || g_shared->quit)) break;
			}
			if (fr == VK_SUCCESS) { LARGE_INTEGER q1; QueryPerformanceCounter(&q1); s.tFenceSeen = q1.QuadPart; }
			if (cpuSignal) {
				if (fr != VK_SUCCESS) vkQueueWaitIdle(h.vk.queue);	// (never signal before the work is done: the game reads the outputs next)
				VkSemaphoreSignalInfo si = { VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO };
				si.semaphore = h.outputReady; si.value = signalValue;
				const VkResult sr = vkSignalSemaphore(h.vk.device, &si);
				if (sr != VK_SUCCESS) { Log("--signal cpu: vkSignalSemaphore failed (%s) at frame %llu: the GPU signals again from now on", VkResultName(sr), (unsigned long long)frameNumber); g_cpuSignal = false; }
			}
		}
		if (g_measure) {	// (--measure) when this frame's own "output ready" is seen from the CPU (a wake-up latency sample; 250 ms at most). (2026-11-11) in every wait mode: with the wait on the GPU this CPU wait (and the fence's) holds the helper's thread each frame: bench only
			LARGE_INTEGER q; QueryPerformanceCounter(&q); if (!useFence) s.tSubmit = q.QuadPart;
			VkSemaphoreWaitInfo own = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO };
			own.semaphoreCount = 1; own.pSemaphores = &h.outputReady; own.pValues = &signalValue;
			if (vkWaitSemaphores(h.vk.device, &own, 250ull * 1000 * 1000) == VK_SUCCESS) { QueryPerformanceCounter(&q); s.tOutSeen = q.QuadPart; } else s.tOutSeen = 0;
		}
		else if (!useFence) s.tWake = s.tSubmit = s.tOutSeen = 0;
		h.lastSubmitted = frameNumber;
		s.frame = frameNumber;
		if (h.capture.active) CaptureFinish(h, s, frameNumber);	// (2026-11-03) waits for this frame, writes the file on a thread

		LARGE_INTEGER now, frequency;
		QueryPerformanceCounter(&now);
		QueryPerformanceFrequency(&frequency);
		if (intact && h.frame.writtenQpc) {
			const uint64_t us = (uint64_t)((now.QuadPart - h.frame.writtenQpc) * 1000000 / frequency.QuadPart);
			h.responseUs[h.responseCount++ % 64] = us;
			g_shared->responseUsAvg = Average(h.responseUs, h.responseCount);
			if (us > g_shared->responseUsMax) g_shared->responseUsMax = (uint32_t)us;
		}
		g_shared->geometries = (uint32_t)h.geometries.size();
		g_shared->triangles = h.triangles;
		g_shared->geometryBytes = h.structures.used;
		g_shared->framesSubmitted++;
		MemoryBarrier();
		g_shared->submittedFrame = (int64_t)frameNumber;
		if (!h.loggedFirst) {
			h.loggedFirst = true;
			Log("first frame %llu submitted (%u ops, %u instances, %u passes)", (unsigned long long)frameNumber, h.frame.opCount, h.frame.instanceCount, h.frame.passCount);
		}
		if ((frameNumber % 600) == 0)
			Log("frame %llu: %u geometries (%llu triangles, %llu MB), %u instances; GPU %.3f ms avg (builds %.3f, scene %.3f, passes %.3f), response %.3f ms avg (max %.3f)",
				(unsigned long long)frameNumber, g_shared->geometries, (unsigned long long)g_shared->triangles, (unsigned long long)(g_shared->geometryBytes >> 20),
				g_shared->lastInstances, g_shared->gpuTimeUsAvg / 1000.0, g_shared->buildUsAvg / 1000.0, g_shared->sceneUsAvg / 1000.0, g_shared->traceUsAvg / 1000.0,
				g_shared->responseUsAvg / 1000.0, g_shared->responseUsMax / 1000.0);
		if (frameNumber % 120 == 0) {	// per-shader pass times (the RT sessions' request): to NVR's log via the status line
			char line[480];
			int n = sprintf_s(line, "pass GPU times (avg of the last 120 frames, ms a run):");
			bool any = false;
			for (uint32_t i = 0; i < NVR_RT_MAX_SHADERS && n > 0 && n < 420; i++) {
				if (!h.passRuns[i]) continue;
				const char* path = (const char*)g_shared->shaderPaths[i];
				const char* name = strrchr(path, '\\');
				name = name ? name + 1 : path;
				n += sprintf_s(line + n, sizeof(line) - n, " %.40s %.3f (%u runs)", name, h.passUs[i] / 1000.0 / h.passRuns[i], h.passRuns[i]);
				h.passUs[i] = 0; h.passRuns[i] = 0;
				any = true;
			}
			if (any) Status("%s", line);
		}
		if (frameNumber % 600 == 0)
			Log("frame %llu: structure memory %llu MB in use of %llu MB in blocks (%u empty blocks given back); compacted %llu structures, %llu -> %llu MB",
				(unsigned long long)frameNumber, (unsigned long long)(h.structures.used >> 20), (unsigned long long)(h.structures.total >> 20),
				h.structures.returned, (unsigned long long)h.compactedCount, (unsigned long long)(h.compactedBefore >> 20), (unsigned long long)(h.compactedAfter >> 20));
		if (frameNumber % 600 == 0 && (h.refits || h.fullBuilds))
			Log("frame %llu: dynamic (actor) geometry: %llu refits in place, %llu full builds so far", (unsigned long long)frameNumber,
				(unsigned long long)h.refits, (unsigned long long)h.fullBuilds);
		if (frameNumber % 600 == 0 && (h.tex.uploaded || h.tex.refused))	// (2026-11-07, protocol 7)
			Log("frame %llu: real textures: %llu alive (%llu MB), %llu uploaded, %llu refused so far", (unsigned long long)frameNumber,
				(unsigned long long)h.tex.alive, (unsigned long long)(h.tex.aliveBytes >> 20), (unsigned long long)h.tex.uploaded, (unsigned long long)h.tex.refused);
		if (frameNumber % 600 == 0 && h.duplicateBuilds)
			Log("frame %llu: %llu duplicate builds skipped so far (the same geometry id twice in a frame: only the last is built)",
				(unsigned long long)frameNumber, (unsigned long long)h.duplicateBuilds);
		if (frameNumber % 600 == 0 && (h.normalsMade || h.normalsNoRoom))	// (2026-11-07 perf-reflfix)
			Log("frame %llu: smooth normals made for %llu geometries (+ %llu refreshed after a pose), %llu vertices, %zu waiting, %llu frames without room",
				(unsigned long long)frameNumber, (unsigned long long)h.normalsMade, (unsigned long long)h.normalsRefreshed,
				(unsigned long long)h.normalsVertices, h.normalsWaiting.size(), (unsigned long long)h.normalsNoRoom);
		return true;
	}

	// (2026-11-07 rt-shutdown) THE HELPER'S WAY OUT (quit, the game gone, a frame that failed). The game's GPU queue waits for
	// "output ready" = N for every frame N it published; a value never signalled kept that queue waiting after a process left, and on
	// the AMD iGPU the driver then reset the display (System event 4101). So, before the helper exits:
	//   1. every published frame not run (next .. latestFrame) is released without work: with the game alive one batch a frame (wait for
	//      the game's inputsReady = N, signal outputReady = N: the game's queue signals N + 1 only after its wait for N); with the game gone
	//      one batch that waits for nothing (its signals may never reach the GPU) and signals outputReady = latestFrame;
	//   2. a CPU wait (bounded) until outputReady reaches the last value queued. When it does not, a submission still waits for an
	//      inputsReady the game never signalled (it died before its signal reached the GPU, or it hangs): inputsReady is signalled from
	//      the CPU (logged as FORCED), then waited for again;
	//   3. a release that could not be submitted (device lost): once the queue signals nothing more, outputReady = latestFrame from the CPU;
	//   4. vkDeviceWaitIdle, bounded (a thread: a hung queue must not keep the process); the pool + semaphores destroyed when idle;
	//   5. the final values in the log and the status line (the game logs it): "exit: ... clean" or "... FORCED".
	struct IdleWait { VkDevice device; VkResult result; };
	DWORD WINAPI IdleWaitMain(void* p) { IdleWait* w = (IdleWait*)p; w->result = vkDeviceWaitIdle(w->device); return 0; }

	void ShutdownDrain(Helper& h, uint64_t next, bool parentGone, const char* why) {
		VkDevice device = h.vk.device;
		const int64_t published = InterlockedCompareExchange64((volatile LONG64*)&g_shared->latestFrame, 0, 0);
		const uint64_t latest = published > 0 ? (uint64_t)published : 0;
		auto value = [&](VkSemaphore s) { uint64_t v = 0; if (s) vkGetSemaphoreCounterValue(device, s, &v); return v; };
		auto waitOutput = [&](uint64_t target, DWORD ms) {
			if (!target) return true;
			VkSemaphoreWaitInfo wait = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO };
			wait.semaphoreCount = 1;
			wait.pSemaphores = &h.outputReady;
			wait.pValues = &target;
			return vkWaitSemaphores(device, &wait, (uint64_t)ms * 1000 * 1000) == VK_SUCCESS;
		};
		const ULONGLONG t0 = GetTickCount64();
		Log("shutdown (%s): frames 1..%llu published, %llu submitted, %llu not run; inputs ready at %llu, output ready at %llu", why,
			(unsigned long long)latest, (unsigned long long)h.lastSubmitted, (unsigned long long)(latest >= next ? latest - next + 1 : 0),
			(unsigned long long)value(h.inputsReady), (unsigned long long)value(h.outputReady));
		bool forced = false;
		uint64_t queued = h.lastSubmitted;	// the highest outputReady value the queue will signal
		bool releaseFailed = false;
		// 1. the release: game alive, ONE BATCH A FRAME (wait inputsReady >= N, signal outputReady = N), all in one vkQueueSubmit. Not one
		//    batch waiting for the last frame's inputs: the game's queue signals inputs ready N + 1 only after its own wait for output ready
		//    N, so that single wait never ends (the RT host's shutdown scene deadlocked on it until the helper forced it, 2026-11-07).
		//    Game gone: one batch, no wait, signal outputReady = latestFrame.
		if (latest >= next && latest > h.lastSubmitted) {
			const uint64_t first = parentGone ? latest : next;
			const size_t count = (size_t)(latest - first + 1);
			std::vector<uint64_t> values(count);
			std::vector<VkTimelineSemaphoreSubmitInfo> timelines(count, { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO });
			std::vector<VkSubmitInfo> batches(count, { VK_STRUCTURE_TYPE_SUBMIT_INFO });
			const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
			for (size_t i = 0; i < count; i++) {
				values[i] = first + i;
				VkTimelineSemaphoreSubmitInfo& t = timelines[i];
				t.waitSemaphoreValueCount = parentGone ? 0 : 1;
				t.pWaitSemaphoreValues = parentGone ? nullptr : &values[i];
				t.signalSemaphoreValueCount = 1;
				t.pSignalSemaphoreValues = &values[i];
				VkSubmitInfo& b = batches[i];
				b.pNext = &t;
				b.waitSemaphoreCount = parentGone ? 0 : 1;
				b.pWaitSemaphores = parentGone ? nullptr : &h.inputsReady;
				b.pWaitDstStageMask = parentGone ? nullptr : &waitStage;
				b.signalSemaphoreCount = 1;
				b.pSignalSemaphores = &h.outputReady;
			}
			const VkResult r = vkQueueSubmit(h.vk.queue, (uint32_t)count, batches.data(), VK_NULL_HANDLE);
			if (r == VK_SUCCESS) {
				queued = latest;
				Log("shutdown: frames %llu..%llu released (%s)", (unsigned long long)next, (unsigned long long)latest,
					parentGone ? "one batch, waits for nothing: the game is gone" : "a batch a frame, each after the game's inputs ready for it");
			}
			else { releaseFailed = true; Log("shutdown: the release submission failed: %s", VkResultName(r)); }
		}
		// 2. the queue signals everything queued
		if (!waitOutput(queued, parentGone ? 1000 : 3000)) {
			const uint64_t in = value(h.inputsReady);
			if (in < queued) {
				VkSemaphoreSignalInfo signal = { VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO };
				signal.semaphore = h.inputsReady;
				signal.value = queued;
				const VkResult r = vkSignalSemaphore(device, &signal);
				Log("shutdown: FORCED: output ready still at %llu of %llu, a submission waits for inputs ready %llu (at %llu, the game %s): signalled from the CPU (%s)",
					(unsigned long long)value(h.outputReady), (unsigned long long)queued, (unsigned long long)queued, (unsigned long long)in,
					parentGone ? "is gone" : "did not signal it", VkResultName(r));
			}
			else Log("shutdown: FORCED: output ready still at %llu of %llu with inputs ready at %llu (the queue is slow or hung)",
				(unsigned long long)value(h.outputReady), (unsigned long long)queued, (unsigned long long)in);
			forced = true;
			if (!waitOutput(queued, 2000)) Log("shutdown: output ready still at %llu of %llu after the release", (unsigned long long)value(h.outputReady), (unsigned long long)queued);
		}
		// 3. a release that never went out: from the CPU, once the queue signals nothing more
		if (releaseFailed) {
			const uint64_t out = value(h.outputReady);
			if (out >= queued && out < latest) {
				VkSemaphoreSignalInfo signal = { VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO };
				signal.semaphore = h.outputReady;
				signal.value = latest;
				Log("shutdown: FORCED: output ready %llu -> %llu from the CPU (%s)", (unsigned long long)out, (unsigned long long)latest, VkResultName(vkSignalSemaphore(device, &signal)));
			}
			forced = true;
		}
		// 4. the GPU idle, bounded
		IdleWait* idle = new IdleWait{ device, VK_TIMEOUT };	// (leaked when the wait times out: the thread may still use it)
		HANDLE thread = CreateThread(nullptr, 64 * 1024, IdleWaitMain, idle, 0, nullptr);
		const bool idleOk = thread && WaitForSingleObject(thread, 3000) == WAIT_OBJECT_0 && idle->result == VK_SUCCESS;
		if (!idleOk) { Log("shutdown: vkDeviceWaitIdle %s: exiting anyway", thread && WaitForSingleObject(thread, 0) == WAIT_OBJECT_0 ? VkResultName(idle->result) : "did not return in 3 s"); forced = true; }
		const uint64_t in = value(h.inputsReady), out = value(h.outputReady);
		if (thread && WaitForSingleObject(thread, 0) == WAIT_OBJECT_0) { CloseHandle(thread); delete idle; }
		if (out < latest) forced = true;
		if (idleOk) {
			if (h.pool) { vkDestroyCommandPool(device, h.pool, nullptr); h.pool = VK_NULL_HANDLE; }
			if (h.inputsReady) { vkDestroySemaphore(device, h.inputsReady, nullptr); h.inputsReady = VK_NULL_HANDLE; }
			if (h.outputReady) { vkDestroySemaphore(device, h.outputReady, nullptr); h.outputReady = VK_NULL_HANDLE; }
		}
		// 5. (the status line: NVR logs it; the RT test host reads it)
		Status("exit: output ready %llu of %llu published frames, inputs ready %llu, GPU %s, %llu ms: %s", (unsigned long long)out, (unsigned long long)latest,
			(unsigned long long)in, idleOk ? "idle" : "NOT idle", (unsigned long long)(GetTickCount64() - t0), forced ? "FORCED (see NvrRtHelper.log)" : "clean");
	}

	int RunHelper(const wchar_t* base, const wchar_t* logName) {
		OpenLog(logName && *logName ? logName : L"NvrRtHelper.log");
		Log("NvrRtHelper (protocol %u) for New Vegas Reloaded, shared block %ls", NVR_RT_PROTOCOL_VERSION, base);
		HANDLE mapping = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, base);
		if (!mapping) { Log("the shared block %ls does not exist (error %lu)", base, GetLastError()); return 2; }
		NvrRtShared* shared = (NvrRtShared*)MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(NvrRtShared));
		if (!shared) { Log("could not map the shared block (error %lu)", GetLastError()); return 2; }
		if (shared->magic != NVR_RT_MAGIC || shared->version != NVR_RT_PROTOCOL_VERSION || shared->size != sizeof(NvrRtShared)) {
			Log("the shared block is of another version (magic 0x%08X, version %u, size %u; this helper: version %u, size %u)", shared->magic,
				shared->version, shared->size, NVR_RT_PROTOCOL_VERSION, (unsigned)sizeof(NvrRtShared));
			return 2;
		}
		const std::wstring frameName = std::wstring(base) + NVR_RT_EVENT_FRAME_SUFFIX, statusName = std::wstring(base) + NVR_RT_EVENT_STATUS_SUFFIX;
		HANDLE frameEvent = OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, frameName.c_str());
		g_statusEvent = OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, statusName.c_str());
		g_shared = shared;
		if (!frameEvent || !g_statusEvent) { Status("the helper's events do not exist"); SetState(NVR_RT_STATE_FAILED); return 2; }
		HANDLE parent = OpenProcess(SYNCHRONIZE, FALSE, shared->parentPid);
		if (!parent) { Status("the game's process %u cannot be opened", shared->parentPid); SetState(NVR_RT_STATE_FAILED); return 2; }
		g_parent = parent;
		if (g_highPriority) {	// (as NvrDlssHelper) the process's WDDM GPU scheduling priority class HIGH (4); the CPU class does not reach the GPU
			typedef LONG(APIENTRY* SetGpuPriorityClass)(HANDLE, int);
			const SetGpuPriorityClass setClass = (SetGpuPriorityClass)GetProcAddress(GetModuleHandleW(L"gdi32.dll") ? GetModuleHandleW(L"gdi32.dll") : LoadLibraryW(L"gdi32.dll"), "D3DKMTSetProcessSchedulingPriorityClass");
			const LONG status = setClass ? setClass(GetCurrentProcess(), 4) : -1;
			Log("GPU priority: the process's GPU scheduling priority class HIGH: %s (NTSTATUS 0x%08lX)", status == 0 ? "set" : "not set", (unsigned long)status);
		}
		Log("start options: signal %s, GPU priority %s, measure %s, timer %s", g_cpuSignal ? "cpu (a fence, then vkSignalSemaphore)" : "gpu", g_highPriority ? "high" : "normal", g_measure ? "on" : "off",
			g_timerResult == -2 ? "as the system gives it" : g_timerResult == 0 ? "1 ms (timeBeginPeriod)" : "1 ms asked, refused");
		Log("start option: %s", g_cpuWait ? "--wait cpu (the helper waits for the game's inputs on the CPU, then submits)" : "--wait gpu (the submission waits on the GPU)");
		if (g_measure && !g_cpuWait) Log("start option: --measure with the wait on the GPU: the helper's thread waits each frame for its own fence and output on the CPU (bench only: it cannot record the next frame meanwhile)");

		for (int i = 0; i < 100 && !shared->setupDone; i++) {
			HANDLE waits[2] = { frameEvent, parent };
			if (WaitForMultipleObjects(2, waits, FALSE, 100) == WAIT_OBJECT_0 + 1) return 0;
		}
		MemoryBarrier();
		if (!shared->setupDone) { Status("NVR did not finish the setup in 10 seconds"); SetState(NVR_RT_STATE_FAILED); return 2; }

		Helper* hp = new Helper();
		Helper& h = *hp;
		auto fail = [&](const char* why) { if (why) Status("%s", why); SetState(NVR_RT_STATE_FAILED); return 3; };
		if (!CreateVulkanDevice(h.vk, shared->deviceLuid, shared->deviceLuidValid != 0, shared->deviceUuid)) return fail(nullptr);
		PipelineCacheOpen(h.vk);	// (2026-11-09) before any pipeline is made
		if (memcmp(h.vk.ids.driverUUID, shared->driverUuid, VK_UUID_SIZE))
			return fail("the helper's Vulkan driver is not the game's (driver UUIDs differ): images cannot be shared");
		h.imageCount = std::min<uint32_t>(shared->imageCount, NVR_RT_MAX_IMAGES);
		if (!h.imageCount) return fail("no arena image");
		for (uint32_t i = 0; i < h.imageCount; i++)
			if (!ImportImage(h.vk, shared->images[i], i, h.images[i])) return fail(nullptr);
		if (h.images[NVR_RT_ARENA_IMAGE].format != VK_FORMAT_R32_SFLOAT) return fail("the arena (image 0) is not R32F");
		if (!ImportTimeline(h.vk, shared->semInputsReady, "inputs-ready", h.inputsReady) ||
			!ImportTimeline(h.vk, shared->semOutputReady, "output-ready", h.outputReady)) return fail(nullptr);

		VkCommandPoolCreateInfo poolInfo = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
		poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
		poolInfo.queueFamilyIndex = h.vk.queueFamily;
		if (vkCreateCommandPool(h.vk.device, &poolInfo, nullptr, &h.pool) != VK_SUCCESS) return fail("Vulkan: vkCreateCommandPool failed");
		for (Slot& s : h.slots) {
			VkCommandBufferAllocateInfo cmdInfo = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
			cmdInfo.commandPool = h.pool;
			cmdInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
			cmdInfo.commandBufferCount = 1;
			if (vkAllocateCommandBuffers(h.vk.device, &cmdInfo, &s.cmd) != VK_SUCCESS) return fail("Vulkan: vkAllocateCommandBuffers failed");
			if (!CreateBuffer(h.vk, sizeof(VkAccelerationStructureInstanceKHR) * NVR_RT_MAX_INSTANCES,
					VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, true, s.instances) ||
				!CreateBuffer(h.vk, (VkDeviceSize)NVR_RT_PASS_CONSTANTS * NVR_RT_MAX_PASSES, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true, s.constants) ||
				!CreateBuffer(h.vk, sizeof(NvrRtInstanceRecord) * NVR_RT_MAX_INSTANCES, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, s.records))
				return fail(nullptr);
		}
		if (h.vk.timestampBits) {
			VkQueryPoolCreateInfo queryInfo = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
			queryInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
			queryInfo.queryCount = kCmdRing * kQueriesPerSlot;
			if (vkCreateQueryPool(h.vk.device, &queryInfo, nullptr, &h.queries) != VK_SUCCESS) h.queries = VK_NULL_HANDLE;
			{
				VkPushConstantRange range = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 40 };
				VkPipelineLayoutCreateInfo layoutInfo = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
				layoutInfo.pushConstantRangeCount = 1;
				layoutInfo.pPushConstantRanges = &range;
				VkShaderModuleCreateInfo moduleInfo = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
				moduleInfo.codeSize = sizeof(kRtArenaGuardSpv);
				moduleInfo.pCode = kRtArenaGuardSpv;
				VkShaderModule module = VK_NULL_HANDLE;
				if (vkCreatePipelineLayout(h.vk.device, &layoutInfo, nullptr, &h.guardLayout) == VK_SUCCESS &&
					vkCreateShaderModule(h.vk.device, &moduleInfo, nullptr, &module) == VK_SUCCESS) {
					VkComputePipelineCreateInfo info = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
					info.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
					info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
					info.stage.module = module;
					info.stage.pName = "main";
					info.layout = h.guardLayout;
					if (vkCreateComputePipelines(h.vk.device, g_pipelineCache, 1, &info, nullptr, &h.guardPipeline) != VK_SUCCESS) h.guardPipeline = VK_NULL_HANDLE;
					vkDestroyShaderModule(h.vk.device, module, nullptr);
				}
				if (!CreateBuffer(h.vk, kCmdRing * 8, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, h.guardResult))
					h.guardResult = Buffer();
				else memset(h.guardResult.mapped, 0, kCmdRing * 8);
				Log("arena guard: %s", h.guardPipeline && h.guardResult.buffer ? "on (indices clamped before every build, sequence texel checked)" : "OFF (pipeline or buffer failed)");
				// (2026-11-07 perf-reflfix) the smooth vertex normals (RtNormals.comp): 40 bytes of push constants, no descriptors
				VkShaderModuleCreateInfo normalsInfo = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
				normalsInfo.codeSize = sizeof(kRtNormalsSpv);
				normalsInfo.pCode = kRtNormalsSpv;
				VkShaderModule normalsModule = VK_NULL_HANDLE;
				if (vkCreatePipelineLayout(h.vk.device, &layoutInfo, nullptr, &h.normalsLayout) == VK_SUCCESS &&
					vkCreateShaderModule(h.vk.device, &normalsInfo, nullptr, &normalsModule) == VK_SUCCESS) {
					VkComputePipelineCreateInfo info = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
					info.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
					info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
					info.stage.module = normalsModule;
					info.stage.pName = "main";
					info.layout = h.normalsLayout;
					if (vkCreateComputePipelines(h.vk.device, g_pipelineCache, 1, &info, nullptr, &h.normalsPipeline) != VK_SUCCESS) h.normalsPipeline = VK_NULL_HANDLE;
					vkDestroyShaderModule(h.vk.device, normalsModule, nullptr);
				}
				Log("smooth normals: %s", h.normalsPipeline ? "on (a packed normal a vertex before its positions, RtNormals.comp)" : "OFF (pipeline failed: flat triangle normals)");
			}
			if (h.vk.cmdWriteAsProperties && h.vk.cmdCopyAs) {
				VkQueryPoolCreateInfo compactInfo = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
				compactInfo.queryType = VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR;
				compactInfo.queryCount = kCmdRing * kCompactPerSlot;
				if (vkCreateQueryPool(h.vk.device, &compactInfo, nullptr, &h.compactQueries) != VK_SUCCESS) h.compactQueries = VK_NULL_HANDLE;
			}
		}
		const SharedImage& arena = h.images[NVR_RT_ARENA_IMAGE];
		if (!CreateBuffer(h.vk, (VkDeviceSize)arena.width * arena.height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT |
				VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, false, h.staging) ||
			!CreateBuffer(h.vk, (VkDeviceSize)kDataWords * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
				VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, false, h.geometryData) ||	// (build input: the displaced copies, 2026-11-07)	// (TRANSFER_SRC: the capture copies it out, 2026-11-03)
			!CreateTlas(h) || !EnsureScratch(h, h.tlasScratch) || !CreatePipelineLayout(h))
			return fail(nullptr);
		{	// (2026-11-07, protocol 6) the scratch store (binding 20): as big as NVR asked, at least 1 MB, cleared before the first pass
			const uint32_t mb = std::min<uint32_t>(std::max<uint32_t>(shared->scratchMB, 1u), 1024u);
			if (!CreateBuffer(h.vk, (VkDeviceSize)mb << 20, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, false, h.scratchStore))
				return fail("Vulkan: the scratch store could not be made");
			Log("scratch store: %u MB (binding %u)", mb, NVR_RT_BINDING_SCRATCH);
		}
		RealTex::Open(h, base, shared->textureStagingMB);	// (2026-11-07, protocol 7) the "-tex" block, when NVR made one
		if (!CreateBuffer(h.vk, 3 * 4096, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, h.probe)) h.probe = Buffer();	// the probe is optional

		// The shaders NVR registered at setup are compiled now (a first use mid-game would hold the game's GPU ~2 s on the iGPU)
		// UNOFFICIAL 2026-11-11 (docs/next/RT-HELPER-STARTUP-2026-11-11.md, change A) built on a few worker threads at once: the start takes
		// about as long as its slowest pipeline instead of the sum (cloud L4 after a path-tracing shader changed: 55-58 s serial, RtPathTrace
		// alone 27-29 s). All are joined before anything below, so "ready" and everything after it are as before. The way back:
		// NVR_RT_HELPER_SERIAL in the environment (any value; the helper inherits the game's environment) or --serial-pipelines = the old
		// serial loop on this thread. Thread safety: BuildPipeline (above) writes nothing shared; each worker writes only its own `built[i]`
		// and `ms[i]` (pre-sized); h.pipelines / h.pipelineTried (a bit-packed vector<bool>: neighbouring bits share a word, so never written
		// from two threads) are sized before the workers start and filled here after the join; a failure's Status() line and its
		// shaderFailures bit are written here after the join, in index order, as Pipeline() writes them; the cache is saved only once, after
		// "ready" (PipelineCacheSave below; g_pipelineCacheLive is still false here, so nothing saves before).
		{	// (the summary line: docs/next/SHADER-COMPILE-TIMES-2026-11-11.md, extended for the threads)
			LARGE_INTEGER freq, wallStart; QueryPerformanceFrequency(&freq);
			auto msSince = [&freq](const LARGE_INTEGER& from) { LARGE_INTEGER now; QueryPerformanceCounter(&now); return (double)(now.QuadPart - from.QuadPart) * 1000.0 / (double)freq.QuadPart; };
			const uint32_t count = std::min<uint32_t>((uint32_t)shared->shaderCount, NVR_RT_MAX_SHADERS);
			std::vector<double> ms(count, 0.0);	// each pipeline's own time (in its worker)
			const bool serialEnv = getenv("NVR_RT_HELPER_SERIAL") != nullptr;
			const unsigned cores = std::thread::hardware_concurrency();	// (0: unknown -> 1 worker)
			const uint32_t byCores = std::min<uint32_t>(std::min<uint32_t>(count, (uint32_t)std::max<int>(1, (int)cores - 1)), 8u);
			// UNOFFICIAL 2026-11-16 (rt-ao-compile) and by free memory: a cold build of one big trace pipeline takes a lot of host memory in the
			// driver (AMD iGPU, no cache: RtAOTrace 6.0 GB, RtPathTrace 4.1 GB committed), and 8 at once peaked at 12.9 GB: out of memory with
			// the game running on a 16 GB PC. One worker per kRtBuildBudget of free physical memory over kRtBuildReserve, at least one; the
			// cached start (every pipeline from NvrRtPipelines.cache) is quick either way.
			const uint64_t kRtBuildBudget = 6ull << 30, kRtBuildReserve = 2ull << 30;
			MEMORYSTATUSEX memStatus = { sizeof(memStatus) };
			const uint64_t availPhys = GlobalMemoryStatusEx(&memStatus) ? memStatus.ullAvailPhys : 0ull;
			const uint32_t byMemory = availPhys > kRtBuildReserve + kRtBuildBudget ? (uint32_t)std::min<uint64_t>((availPhys - kRtBuildReserve) / kRtBuildBudget, 8ull) : 1u;
			const uint32_t want = std::max<uint32_t>(1u, std::min<uint32_t>(byCores, byMemory));
			Log("start pipelines: %u worker(s) at most: %u by the cores, %u by free memory (%llu MB free)", want, byCores, byMemory, (unsigned long long)(availPhys >> 20));
			uint32_t workers = 0;
			char mode[160];
			QueryPerformanceCounter(&wallStart);
			if (serialEnv || g_serialPipelines || count <= 1) {
				snprintf(mode, sizeof(mode), "serial (%s)", serialEnv ? "NVR_RT_HELPER_SERIAL is set" : g_serialPipelines ? "--serial-pipelines" : "one pipeline or none");
				Log("start pipelines: building %u, %s", count, mode);
				for (uint32_t i = 0; i < count; i++) { LARGE_INTEGER a; QueryPerformanceCounter(&a); Pipeline(h, i); ms[i] = msSince(a); }
			} else {
				struct Built { VkPipeline pipeline = VK_NULL_HANDLE; std::string failure; };
				std::vector<Built> built(count);
				// the biggest .spv first: the path tracer's pipelines start at once, the small ones fill the other workers
				std::vector<uint32_t> order(count);
				std::vector<uint64_t> bytes(count, 0);
				for (uint32_t i = 0; i < count; i++) {
					order[i] = i;
					char path[261] = {};
					memcpy(path, shared->shaderPaths[i], 260);
					WIN32_FILE_ATTRIBUTE_DATA fa;
					if (GetFileAttributesExA(path, GetFileExInfoStandard, &fa)) bytes[i] = ((uint64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
				}
				std::stable_sort(order.begin(), order.end(), [&bytes](uint32_t x, uint32_t y) { return bytes[x] > bytes[y]; });
				if (h.pipelines.size() < NVR_RT_MAX_SHADERS) { h.pipelines.resize(NVR_RT_MAX_SHADERS, VK_NULL_HANDLE); h.pipelineTried.resize(NVR_RT_MAX_SHADERS, false); }
				std::atomic<uint32_t> nextJob(0);
				auto work = [&](bool ownThread) {
					// (the helper runs at ABOVE_NORMAL priority class: below-normal threads there still sit above the game's normal ones)
					if (ownThread) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
					for (uint32_t job = nextJob.fetch_add(1); job < count; job = nextJob.fetch_add(1)) {
						const uint32_t i = order[job];
						LARGE_INTEGER a; QueryPerformanceCounter(&a);
						built[i].pipeline = BuildPipeline(h, i, built[i].failure);
						ms[i] = msSince(a);
					}
				};
				Log("start pipelines: building %u on up to %u worker threads (%u hardware threads)", count, want, cores);
				std::vector<std::thread> pool;
				for (uint32_t t = 0; t < want; t++) {
					try { pool.emplace_back(work, true); }
					catch (...) { Log("start pipelines: worker thread %u could not be started", t); break; }
				}
				workers = (uint32_t)pool.size();
				if (!workers) work(false);	// no thread at all: this thread builds them, one after another
				for (std::thread& t : pool) t.join();
				if (workers) snprintf(mode, sizeof(mode), "parallel, %u worker thread%s", workers, workers == 1 ? "" : "s");
				else snprintf(mode, sizeof(mode), "serial (no worker thread could be started)");
				// UNOFFICIAL 2026-11-11 (the no-game test on an integrated GPU: with 8 workers both path tracing pipelines failed with
				// VK_ERROR_OUT_OF_HOST_MEMORY, and alone, one after another, both built in 16 s each): several big compiles at once can
				// run a driver out of memory that has room for each alone. A pipeline that failed next to others is built once more
				// here, by itself, before it counts as failed.
				if (workers > 1) for (uint32_t i = 0; i < count; i++) {
					if (built[i].failure.empty()) continue;
					const std::string first = built[i].failure;
					const auto retryStart = std::chrono::steady_clock::now();
					built[i].failure.clear();
					built[i].pipeline = BuildPipeline(h, i, built[i].failure);
					const double retryMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - retryStart).count();
					ms[i] += retryMs;
					Log("start pipelines: trace shader %u failed next to the others (%s); built alone: %s after %.0f ms", i, first.c_str(),
						built[i].failure.empty() ? "ok" : "failed again", retryMs);
				}
				for (uint32_t i = 0; i < count; i++) {	// as Pipeline() does, now on this thread
					h.pipelineTried[i] = true;
					if (!built[i].failure.empty()) {
						Status("%s", built[i].failure.c_str());
						InterlockedOr64((volatile LONG64*)&shared->shaderFailures, (LONG64)(1ull << i));
					} else h.pipelines[i] = built[i].pipeline;
				}
			}
			const double wallMs = msSince(wallStart);
			double sumMs = 0.0;
			uint32_t failed = 0, quick = 0;
			std::vector<uint32_t> slow(count);
			for (uint32_t i = 0; i < count; i++) {
				slow[i] = i;
				sumMs += ms[i];
				if (i >= h.pipelines.size() || !h.pipelines[i]) failed++;
				else if (ms[i] < 50.0) quick++;
			}
			std::stable_sort(slow.begin(), slow.end(), [&ms](uint32_t x, uint32_t y) { return ms[x] > ms[y]; });
			std::string slowest;
			for (uint32_t k = 0; k < count && k < 8; k++) {
				char name[261] = {};
				memcpy(name, shared->shaderPaths[slow[k]], 260);
				const char* file = strrchr(name, '\\');
				char one[96];
				snprintf(one, sizeof(one), "%s%.48s %.0f", k ? ", " : "", file ? file + 1 : name, ms[slow[k]]);
				slowest += one;
			}
			Log("start pipelines: %u in %.0f ms wall, %s (their own times add up to %.0f ms); %u failed; %u built in under 50 ms (likely from the pipeline cache: the driver is not asked which were); slowest (ms): %s",
				count, wallMs, mode, sumMs, failed, quick, slowest.empty() ? "none" : slowest.c_str());
		}

		h.dataWords.Init(kDataWords);
		if (DevSwitches()) ReadCaptureSpec(g_exeDir + L"\\NvrRtHelper.capture-at", h.capture.spec);	// UNOFFICIAL 2026-11-03: a capture at a given frame (CaptureSpec)
		// The first structure block and a build scratch now, not in the first frame (on the iGPU with the game running, the first
		// allocations took seconds: the game's GPU would have waited for them)
		{
			uint32_t block = 0;
			VkDeviceSize offset = 0;
			if (h.structures.Allocate(h.vk, 256, block, offset)) h.structures.Free(h.vk, block, offset, 256);
			if (!EnsureScratch(h, 16ull << 20)) return fail(nullptr);
		}
		// (2026-11-06, validation: "expects ... VK_IMAGE_LAYOUT_GENERAL, instead current layout is VK_IMAGE_LAYOUT_UNDEFINED") the shared
		// images are used in GENERAL from the first frame but were never put there: one transition, now, before the game writes anything
		// (it waits for READY), so dropping the old (empty) contents is harmless. NVIDIA is the stricter driver about layouts.
		{
			std::vector<VkImageMemoryBarrier> to;
			for (uint32_t i = 0; i < h.imageCount; i++) {
				if (!h.images[i].image) continue;
				VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
				b.srcAccessMask = 0;
				b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
				b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
				b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
				b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
				b.image = h.images[i].image;
				b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS };
				to.push_back(b);
			}
			VkCommandBuffer cmd = h.slots[0].cmd;
			VkCommandBufferBeginInfo begin = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
			begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
			if (!to.empty() && vkBeginCommandBuffer(cmd, &begin) == VK_SUCCESS) {
				vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, (uint32_t)to.size(), to.data());
				if (vkEndCommandBuffer(cmd) == VK_SUCCESS) {
					VkSubmitInfo submit = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
					submit.commandBufferCount = 1;
					submit.pCommandBuffers = &cmd;
					if (vkQueueSubmit(h.vk.queue, 1, &submit, VK_NULL_HANDLE) == VK_SUCCESS) vkQueueWaitIdle(h.vk.queue);
				}
				vkResetCommandBuffer(cmd, 0);
			}
		}
		// (2026-11-07 ptaaa-omm, protocol 9) VK_EXT_opacity_micromap: the hardware's reading of a known micromap checked once, before any
		// frame (NvrRtOmm.inl SelfTest); without the extension nothing happens (the shaders' alpha test as before)
		if (h.vk.omm) Omm::SelfTest(h);
		shared->ommState = NVR_RT_OMM_STATE_OFF;
		shared->ommFlags = (h.vk.omm ? NVR_RT_OMM_FLAG_EXTENSION : 0u) | (Omm::g_omm.hwOk ? NVR_RT_OMM_FLAG_HW_TESTED : 0u);
		Status("ready: ray tracing on %s, the game's GPU (found by %s; %u shared images, arena %ux%u; opacity micromaps: %s)", h.vk.properties.deviceName, h.vk.matchedBy,
			h.imageCount, arena.width, arena.height, !h.vk.omm ? "no (no VK_EXT_opacity_micromap)" : Omm::g_omm.hwOk ? "yes (self-test passed)" : "no (self-test failed)");
		SetState(NVR_RT_STATE_READY);
		PipelineCacheSave(h.vk.device, "after the start's pipelines");	// (2026-11-09; the game may stop the helper without a word later)

		// (2026-11-07 rt-shutdown) every way out of this loop goes through ShutdownDrain (above): the frames published but not run get their
		// outputReady signal, the GPU goes idle, then the process exits. quit and the game's death are checked between frames too.
		uint64_t next = 1;
		bool parentGone = false;
		const char* why = nullptr;
		while (!why) {
			HANDLE waits[2] = { frameEvent, parent };
			const DWORD w = WaitForMultipleObjects(2, waits, FALSE, 250);
			if (w == WAIT_OBJECT_0 + 1) { parentGone = true; why = "the game exited"; break; }
			if (shared->quit) { why = "NVR asked the helper to exit"; break; }
			for (uint32_t i = 0; i < std::min<uint32_t>((uint32_t)shared->shaderCount, NVR_RT_MAX_SHADERS); i++) Pipeline(h, i);	// shaders registered later
			const int64_t latest = InterlockedCompareExchange64((volatile LONG64*)&shared->latestFrame, 0, 0);
			MemoryBarrier();
			while ((int64_t)next <= latest) {
				if (WaitForSingleObject(parent, 0) == WAIT_OBJECT_0) { parentGone = true; why = "the game exited (between frames)"; break; }
				if (shared->quit) { why = "NVR asked the helper to exit (between frames)"; break; }
				if (!ProcessFrame(h, next, parent)) {	// (that frame was not submitted: ShutdownDrain releases it)
					parentGone = WaitForSingleObject(parent, 0) == WAIT_OBJECT_0;
					why = parentGone ? "the game exited (during a frame)" : shared->quit ? "NVR asked the helper to exit (during a frame)" : "a frame failed (the message above)";
					Log("stopping at frame %llu: %s", (unsigned long long)next, why);
					break;
				}
				next++;
			}
		}
		Log("%s", why);
		ShutdownDrain(h, next, parentGone, why);
		if (shared->state != NVR_RT_STATE_FAILED) SetState(NVR_RT_STATE_EXITED);
		Log("exit after %llu frames%s", (unsigned long long)shared->framesSubmitted, parentGone ? " (the game is gone)" : "");
		if (g_log) fclose(g_log);
		ExitProcess(0);
	}

	int RunProbe() {
		g_console = true;
		OpenLog(L"NvrRtHelper-probe.log");
		Log("NvrRtHelper probe (RT protocol %u, shared block %u bytes; AssetServer protocol %u)",
			NVR_RT_PROTOCOL_VERSION, (unsigned)sizeof(NvrRtShared), NVR_ASSET_PROTOCOL_VERSION);
		bool rtOk = false, assetOk = false;
		{
			VulkanDevice vkAsset;
			assetOk = CreateVulkanDevice(vkAsset, nullptr, false, nullptr, false);
			Log("probe: AssetServer: %s%s%s", assetOk ? "supported" : "unsupported",
				assetOk ? " on " : "", assetOk ? vkAsset.properties.deviceName : "");
			if (assetOk) {
				vkDestroyDevice(vkAsset.device, nullptr);
				vkDestroyInstance(vkAsset.instance, nullptr);
			}
		}
		{
			VulkanDevice vk;
			if (!CreateVulkanDevice(vk, nullptr, false, nullptr, true)) {
				Log("probe: RT: unsupported (no GPU here can run the ray tracing helper)");
			} else {
				rtOk = true;
				Log("probe: RT: supported on %s", vk.properties.deviceName);
				uint32_t n = 0;
				vkEnumerateDeviceExtensionProperties(vk.physical, nullptr, &n, nullptr);
				std::vector<VkExtensionProperties> exts(n);
				vkEnumerateDeviceExtensionProperties(vk.physical, nullptr, &n, exts.data());
				Log("probe: VK_KHR_ray_tracing_position_fetch %s, VK_KHR_ray_tracing_pipeline %s, VK_EXT_opacity_micromap %s (%s)", HasExtension(exts, "VK_KHR_ray_tracing_position_fetch") ? "yes" : "no",
					HasExtension(exts, VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME) ? "yes" : "no", HasExtension(exts, VK_EXT_OPACITY_MICROMAP_EXTENSION_NAME) ? "yes" : "no",
					vk.omm ? "usable: alpha-tested geometry can get micromaps" : "not usable here: the shaders' alpha test as before");
				vkDestroyDevice(vk.device, nullptr);
				vkDestroyInstance(vk.instance, nullptr);
			}
		}
		return (rtOk || assetOk) ? 0 : 1;
	}

#include "NvrAssetServer.inl"	// UNOFFICIAL 2026-12-06 (1.10-assetbank): RunAssetServer, --asset-server
#include "NvrRtReplay.inl"	// UNOFFICIAL 2026-11-03 (claude/rt-replay): RunReplay, --replay <capture>
}

int wmain(int argc, wchar_t** argv) {
	InitializeCriticalSection(&g_logLock);
	g_exeDir = ExeDir();
	const wchar_t* logName = nullptr;	// (2026-11-07 rt-shutdown) --log <file name> (next to the exe): a second helper's own log (the RT test host)
	for (int i = 1; i + 1 < argc; i++) if (!wcscmp(argv[i], L"--log")) logName = argv[i + 1];
	for (int i = 1; i + 1 < argc; i++) if (!wcscmp(argv[i], L"--wait")) g_cpuWait = !wcscmp(argv[i + 1], L"cpu");	// UNOFFICIAL 2026-11-10
	for (int i = 1; i + 1 < argc; i++) if (!wcscmp(argv[i], L"--gpu-priority")) g_highPriority = !wcscmp(argv[i + 1], L"high");
	for (int i = 1; i < argc; i++) if (!wcscmp(argv[i], L"--measure")) g_measure = true;
	for (int i = 1; i < argc; i++) if (!wcscmp(argv[i], L"--dev")) g_dev = true;	// (2026-11-17) the developer files next to the exe count (DevSwitches)
	for (int i = 1; i + 1 < argc; i++) if (!wcscmp(argv[i], L"--signal")) g_cpuSignal = !wcscmp(argv[i + 1], L"cpu");	// (needs --wait cpu)
	for (int i = 1; i < argc; i++) if (!wcscmp(argv[i], L"--timer-1ms")) {	// UNOFFICIAL 2026-11-10 (bench): this process's timer resolution 1 ms (per process since Windows 10 2004)
		typedef UINT(WINAPI* TimeBegin)(UINT);
		const HMODULE winmm = LoadLibraryW(L"winmm.dll");
		const TimeBegin begin = winmm ? (TimeBegin)GetProcAddress(winmm, "timeBeginPeriod") : nullptr;
		g_timerResult = begin ? (int)begin(1) : -1;
	}
	for (int i = 1; i < argc; i++) if (!wcscmp(argv[i], L"--serial-pipelines")) g_serialPipelines = true;	// (2026-11-11) as NVR_RT_HELPER_SERIAL: the start's pipelines one after another
	for (int i = 1; i < argc; i++) if (!wcscmp(argv[i], L"--asset-server")) return NvrAsset::RunAssetServer(argc, argv, logName);
	for (int i = 1; i < argc; i++) {
		if (!wcscmp(argv[i], L"--shm") && i + 1 < argc) return RunHelper(argv[i + 1], logName);
		if (!wcscmp(argv[i], L"--probe")) return RunProbe();
		if (!wcscmp(argv[i], L"--replay")) return RunReplay(argc, argv);
	}
	printf("NvrRtHelper: started by New Vegas Reloaded. By hand: --probe (can this PC run it?), --replay <capture.nvrcap> (docs/next/RT-REPLAY.md).\n");
	return 1;
}
