#pragma once
// UNOFFICIAL 2026-12-26: Single-Swapchain Virtual Proxy at nvoglv32.dll's Vulkan ICD boundary.
//
// How this achieves TRUE 120/180/240 Hz hardware G-SYNC for DLSS 4 Frame Generation in 32-bit Fallout: New Vegas:
//   - Intercepts nvoglv32.dll!vk_icdGetInstanceProcAddr BELOW vulkan-1.dll, ReShade32.dll, RTSSVkLayer32.dll,
//     and SteamOverlayVulkanLayer.dll.
//   - Keeps EXACTLY ONE VkInstance, ONE VkDevice (DXVK's), and ONE VkSwapchainKHR (owned by foreground FalloutNV.exe ->
//     TRUE hardware G-SYNC on Windows 11, 0 MB extra 32-bit VA, zero SteamOverlayVulkanLayer / ReShade double-init!).
//   - Hands DXVK / ReShade / RTSS / Steam virtual offscreen VkImages (same format/mutable flags) so:
//       * ReShade runs ONCE per real frame at 60 FPS (zero double-grading, ReShade menu 100% visible)
//       * RTSS sees 60 real FPS (59.95 Front Edge Sync / Reflex works 100% untouched)
//       * Steam Overlay runs ONCE per real frame on a single swapchain (zero crash)
//   - When FrameGen is OFF / menus / ReShade menu / VS menu: passthrough blits virtual -> real swapchain at 60 Hz G-SYNC.
//   - When FrameGen is ON in 3D gameplay: swallows DXVK's duplicate real-frame present and lets a decoupled pacing thread
//     blit 64-bit NvrDlssHelper.exe's zero-copy 5x4 VRAM bundle ring directly onto the ONE real VkSwapchainKHR at
//     120 / 180 / 240 Hz true hardware G-SYNC (~0.09 ms submit+present, zero overlay window, zero mouse escape)!

#include <windows.h>
#include <mmsystem.h>
#pragma comment(lib, "winmm.lib")
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <string>
#include <vector>
#include "../../tools/nvr-dlss-helper/NvrDlssProtocol.h"
#include "NvrDxvkExt.h"

namespace NvrVkSwapProxy {

	// ---- Minimal Vulkan 1.2 + Win32 KHR declarations (exact x86 __stdcall ABI) ----
	using VkFlags          = uint32_t;
	using VkBool32         = uint32_t;
	using VkDeviceSize     = uint64_t;
	using VkResult         = int32_t;
	using VkInstance       = struct VkInstance_T*;
	using VkPhysicalDevice = struct VkPhysicalDevice_T*;
	using VkDevice         = struct VkDevice_T*;
	using VkQueue          = struct VkQueue_T*;
	using VkCommandBuffer  = struct VkCommandBuffer_T*;
	using VkImage          = uint64_t;
	using VkDeviceMemory   = uint64_t;
	using VkSemaphore      = uint64_t;
	using VkFence          = uint64_t;
	using VkCommandPool    = uint64_t;
	using VkSurfaceKHR     = uint64_t;
	using VkSwapchainKHR   = uint64_t;

	constexpr VkResult VK_SUCCESS = 0;
	constexpr VkResult VK_SUBOPTIMAL_KHR = 1000001003;
	constexpr VkResult VK_ERROR_OUT_OF_DATE_KHR = -1000001004;
	constexpr uint32_t VK_TRUE = 1;
	constexpr uint32_t VK_QUEUE_FAMILY_IGNORED = ~0u;
	constexpr uint32_t VK_FORMAT_R8G8B8A8_UNORM = 37;
	constexpr uint32_t VK_FORMAT_B8G8R8A8_UNORM = 44;
	constexpr uint32_t VK_IMAGE_LAYOUT_UNDEFINED = 0;
	constexpr uint32_t VK_IMAGE_LAYOUT_GENERAL = 1;
	constexpr uint32_t VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL = 6;
	constexpr uint32_t VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL = 7;
	constexpr uint32_t VK_IMAGE_LAYOUT_PRESENT_SRC_KHR = 1000001002;

	struct VkBaseInStructure { uint32_t sType; const VkBaseInStructure* pNext; };
	struct VkExtent2D { uint32_t width, height; };
	struct VkExtent3D { uint32_t width, height, depth; };
	struct VkOffset3D { int32_t x, y, z; };
	struct VkImageSubresourceRange { uint32_t aspectMask, baseMipLevel, levelCount, baseArrayLayer, layerCount; };
	struct VkImageSubresourceLayers { uint32_t aspectMask, mipLevel, baseArrayLayer, layerCount; };
	struct VkMemoryType { VkFlags propertyFlags; uint32_t heapIndex; };
	struct VkMemoryHeap { VkDeviceSize size; VkFlags flags; };
	struct VkPhysicalDeviceMemoryProperties {
		uint32_t memoryTypeCount;
		VkMemoryType memoryTypes[32];
		uint32_t memoryHeapCount;
		VkMemoryHeap memoryHeaps[16];
	};
	struct VkMemoryRequirements { VkDeviceSize size, alignment; uint32_t memoryTypeBits; };
	struct VkQueueFamilyProperties {
		VkFlags    queueFlags;
		uint32_t   queueCount;
		uint32_t   timestampValidBits;
		VkExtent3D minImageTransferGranularity;
	};
	struct VkDeviceQueueCreateInfo {
		uint32_t sType; const void* pNext; VkFlags flags; uint32_t queueFamilyIndex;
		uint32_t queueCount; const float* pQueuePriorities;
	};
	struct VkDeviceCreateInfo {
		uint32_t sType; const void* pNext; VkFlags flags;
		uint32_t queueCreateInfoCount; const VkDeviceQueueCreateInfo* pQueueCreateInfos;
		uint32_t enabledLayerCount; const char* const* ppEnabledLayerNames;
		uint32_t enabledExtensionCount; const char* const* ppEnabledExtensionNames;
		const void* pEnabledFeatures;
	};
	struct VkDeviceQueueInfo2 { uint32_t sType; const void* pNext; VkFlags flags; uint32_t queueFamilyIndex; uint32_t queueIndex; };
	struct VkExternalMemoryImageCreateInfo { uint32_t sType; const void* pNext; VkFlags handleTypes; };
	struct VkImageFormatListCreateInfo { uint32_t sType; const void* pNext; uint32_t viewFormatCount; const uint32_t* pViewFormats; };
	struct VkImageCreateInfo {
		uint32_t sType; const void* pNext; VkFlags flags; uint32_t imageType; uint32_t format;
		VkExtent3D extent; uint32_t mipLevels, arrayLayers, samples, tiling;
		VkFlags usage; uint32_t sharingMode, queueFamilyIndexCount; const uint32_t* pQueueFamilyIndices; uint32_t initialLayout;
	};
	struct VkMemoryDedicatedAllocateInfo { uint32_t sType; const void* pNext; VkImage image; uint64_t buffer; };
	struct VkImportMemoryWin32HandleInfoKHR { uint32_t sType; const void* pNext; uint32_t handleType; HANDLE handle; LPCWSTR name; };
	struct VkMemoryAllocateInfo { uint32_t sType; const void* pNext; VkDeviceSize allocationSize; uint32_t memoryTypeIndex; };
	struct VkMemoryWin32HandlePropertiesKHR { uint32_t sType; void* pNext; uint32_t memoryTypeBits; };
	struct VkSemaphoreCreateInfo { uint32_t sType; const void* pNext; VkFlags flags; };
	struct VkFenceCreateInfo { uint32_t sType; const void* pNext; VkFlags flags; };
	struct VkCommandPoolCreateInfo { uint32_t sType; const void* pNext; VkFlags flags; uint32_t queueFamilyIndex; };
	struct VkCommandBufferAllocateInfo { uint32_t sType; const void* pNext; VkCommandPool commandPool; uint32_t level, commandBufferCount; };
	struct VkCommandBufferBeginInfo { uint32_t sType; const void* pNext; VkFlags flags; const void* pInheritanceInfo; };
	struct VkSwapchainCreateInfoKHR {
		uint32_t sType; const void* pNext; VkFlags flags; VkSurfaceKHR surface;
		uint32_t minImageCount, imageFormat, imageColorSpace;
		VkExtent2D imageExtent; uint32_t imageArrayLayers; VkFlags imageUsage;
		uint32_t imageSharingMode, queueFamilyIndexCount; const uint32_t* pQueueFamilyIndices;
		uint32_t preTransform, compositeAlpha, presentMode; VkBool32 clipped; VkSwapchainKHR oldSwapchain;
	};
	struct VkAcquireNextImageInfoKHR {
		uint32_t sType; const void* pNext; VkSwapchainKHR swapchain; uint64_t timeout;
		VkSemaphore semaphore; VkFence fence; uint32_t deviceMask;
	};
	struct VkSwapchainPresentFenceInfoEXT {
		uint32_t sType; const void* pNext; uint32_t swapchainCount; const VkFence* pFences;
	};
	struct VkImageMemoryBarrier {
		uint32_t sType; const void* pNext; VkFlags srcAccessMask, dstAccessMask;
		uint32_t oldLayout, newLayout, srcQueueFamilyIndex, dstQueueFamilyIndex;
		VkImage image; VkImageSubresourceRange subresourceRange;
	};
	struct VkImageCopy {
		VkImageSubresourceLayers srcSubresource;
		VkOffset3D               srcOffset;
		VkImageSubresourceLayers dstSubresource;
		VkOffset3D               dstOffset;
		VkExtent3D               extent;
	};
	struct VkImageBlit {
		VkImageSubresourceLayers srcSubresource; VkOffset3D srcOffsets[2];
		VkImageSubresourceLayers dstSubresource; VkOffset3D dstOffsets[2];
	};
	struct VkSubmitInfo {
		uint32_t sType; const void* pNext;
		uint32_t waitSemaphoreCount; const VkSemaphore* pWaitSemaphores; const VkFlags* pWaitDstStageMask;
		uint32_t commandBufferCount; const VkCommandBuffer* pCommandBuffers;
		uint32_t signalSemaphoreCount; const VkSemaphore* pSignalSemaphores;
	};
	struct VkPresentInfoKHR {
		uint32_t sType; const void* pNext;
		uint32_t waitSemaphoreCount; const VkSemaphore* pWaitSemaphores;
		uint32_t swapchainCount; const VkSwapchainKHR* pSwapchains; const uint32_t* pImageIndices;
		VkResult* pResults;
	};

	struct ImportedImg {
		VkImage        image  = 0;
		VkDeviceMemory memory = 0;
		uint32_t       width  = 0;
		uint32_t       height = 0;
		uint32_t       format = 0;
	};

	namespace detail {
		using PfnIcdGipa        = void* (__stdcall*)(VkInstance, const char*);
		using PfnIcdGdpa        = void* (__stdcall*)(VkDevice, const char*);
		using PfnCreateDevice   = VkResult (__stdcall*)(VkPhysicalDevice, const VkDeviceCreateInfo*, const void*, VkDevice*);
		using PfnGetPhysMem     = void (__stdcall*)(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties*);
		using PfnGetPhysQfp     = void (__stdcall*)(VkPhysicalDevice, uint32_t*, VkQueueFamilyProperties*);
		using PfnEnumPhys       = VkResult (__stdcall*)(VkInstance, uint32_t*, VkPhysicalDevice*);
		using PfnGetDevQueue    = void (__stdcall*)(VkDevice, uint32_t, uint32_t, VkQueue*);
		using PfnGetDevQueue2   = void (__stdcall*)(VkDevice, const VkDeviceQueueInfo2*, VkQueue*);
		using PfnQueueSubmit    = VkResult (__stdcall*)(VkQueue, uint32_t, const VkSubmitInfo*, VkFence);
		using PfnQueueSubmit2   = VkResult (__stdcall*)(VkQueue, uint32_t, const void*, VkFence);
		using PfnQueueWaitIdle  = VkResult (__stdcall*)(VkQueue);
		using PfnDevWaitIdle    = VkResult (__stdcall*)(VkDevice);
		using PfnCreateSc       = VkResult (__stdcall*)(VkDevice, const VkSwapchainCreateInfoKHR*, const void*, VkSwapchainKHR*);
		using PfnDestroySc      = void (__stdcall*)(VkDevice, VkSwapchainKHR, const void*);
		using PfnGetScImgs      = VkResult (__stdcall*)(VkDevice, VkSwapchainKHR, uint32_t*, VkImage*);
		using PfnAcqNext        = VkResult (__stdcall*)(VkDevice, VkSwapchainKHR, uint64_t, VkSemaphore, VkFence, uint32_t*);
		using PfnAcqNext2       = VkResult (__stdcall*)(VkDevice, const VkAcquireNextImageInfoKHR*, uint32_t*);
		using PfnQueuePresent   = VkResult (__stdcall*)(VkQueue, const VkPresentInfoKHR*);
		using PfnWaitPresent    = VkResult (__stdcall*)(VkDevice, VkSwapchainKHR, uint64_t, uint64_t);
		using PfnWaitPresent2   = VkResult (__stdcall*)(VkDevice, VkSwapchainKHR, const void*);

		struct DevFns {
			VkResult (__stdcall* CreateImage)(VkDevice, const VkImageCreateInfo*, const void*, VkImage*) = nullptr;
			void     (__stdcall* DestroyImage)(VkDevice, VkImage, const void*) = nullptr;
			void     (__stdcall* GetImageMemoryRequirements)(VkDevice, VkImage, VkMemoryRequirements*) = nullptr;
			VkResult (__stdcall* GetMemoryWin32HandlePropertiesKHR)(VkDevice, uint32_t, HANDLE, VkMemoryWin32HandlePropertiesKHR*) = nullptr;
			VkResult (__stdcall* AllocateMemory)(VkDevice, const VkMemoryAllocateInfo*, const void*, VkDeviceMemory*) = nullptr;
			void     (__stdcall* FreeMemory)(VkDevice, VkDeviceMemory, const void*) = nullptr;
			VkResult (__stdcall* BindImageMemory)(VkDevice, VkImage, VkDeviceMemory, VkDeviceSize) = nullptr;
			VkResult (__stdcall* CreateSemaphore)(VkDevice, const VkSemaphoreCreateInfo*, const void*, VkSemaphore*) = nullptr;
			void     (__stdcall* DestroySemaphore)(VkDevice, VkSemaphore, const void*) = nullptr;
			VkResult (__stdcall* CreateFence)(VkDevice, const VkFenceCreateInfo*, const void*, VkFence*) = nullptr;
			void     (__stdcall* DestroyFence)(VkDevice, VkFence, const void*) = nullptr;
			VkResult (__stdcall* WaitForFences)(VkDevice, uint32_t, const VkFence*, VkBool32, uint64_t) = nullptr;
			VkResult (__stdcall* ResetFences)(VkDevice, uint32_t, const VkFence*) = nullptr;
			VkResult (__stdcall* CreateCommandPool)(VkDevice, const VkCommandPoolCreateInfo*, const void*, VkCommandPool*) = nullptr;
			void     (__stdcall* DestroyCommandPool)(VkDevice, VkCommandPool, const void*) = nullptr;
			VkResult (__stdcall* AllocateCommandBuffers)(VkDevice, const VkCommandBufferAllocateInfo*, VkCommandBuffer*) = nullptr;
			VkResult (__stdcall* ResetCommandBuffer)(VkCommandBuffer, VkFlags) = nullptr;
			VkResult (__stdcall* BeginCommandBuffer)(VkCommandBuffer, const VkCommandBufferBeginInfo*) = nullptr;
			VkResult (__stdcall* EndCommandBuffer)(VkCommandBuffer) = nullptr;
			void     (__stdcall* CmdPipelineBarrier)(VkCommandBuffer, VkFlags, VkFlags, VkFlags, uint32_t, const void*, uint32_t, const void*, uint32_t, const VkImageMemoryBarrier*) = nullptr;
			void     (__stdcall* CmdCopyImage)(VkCommandBuffer, VkImage, uint32_t, VkImage, uint32_t, uint32_t, const VkImageCopy*) = nullptr;
			void     (__stdcall* CmdBlitImage)(VkCommandBuffer, VkImage, uint32_t, VkImage, uint32_t, uint32_t, const VkImageBlit*, uint32_t) = nullptr;
		};

		inline PfnIcdGipa       sOrigIcdGipa      = nullptr;
		inline PfnIcdGdpa       sOrigIcdGdpa      = nullptr;
		inline PfnCreateDevice  sOrigCreateDevice = nullptr;
		inline PfnGetDevQueue   sOrigGetDevQueue  = nullptr;
		inline PfnGetDevQueue2  sOrigGetDevQueue2 = nullptr;
		inline PfnQueueSubmit   sOrigQueueSubmit  = nullptr;
		inline PfnQueueSubmit2  sOrigQueueSubmit2 = nullptr;
		inline PfnQueueWaitIdle sOrigQueueWaitIdle = nullptr;
		inline PfnDevWaitIdle   sOrigDevWaitIdle  = nullptr;
		inline PfnCreateSc      sOrigCreateSc     = nullptr;
		inline PfnDestroySc     sOrigDestroySc    = nullptr;
		inline PfnGetScImgs     sOrigGetScImgs    = nullptr;
		inline PfnAcqNext       sOrigAcqNext      = nullptr;
		inline PfnAcqNext2      sOrigAcqNext2     = nullptr;
		inline PfnQueuePresent  sOrigQueuePresent = nullptr;
		inline PfnWaitPresent   sOrigWaitPresent  = nullptr;
		inline PfnWaitPresent2  sOrigWaitPresent2 = nullptr;
		inline DevFns           sFn = {};

		inline bool             sInstalled     = false;
		inline bool             sLocksInit     = false;
		inline CRITICAL_SECTION sQueueLock     = {};
		inline CRITICAL_SECTION sPresentQueueLock = {};
		inline CRITICAL_SECTION sSwapLock      = {};
		inline CRITICAL_SECTION sHelperLock    = {};
		inline LARGE_INTEGER    sQpcFreq       = {};

		inline VkInstance       sIcdInst       = nullptr;
		inline VkPhysicalDevice sIcdPhys       = nullptr;
		inline VkDevice         sIcdDev        = nullptr;
		inline uint32_t         sQueueFam      = 0;
		inline VkQueue          sGraphicsQueue = nullptr;
		inline VkQueue          sPresentQueue  = nullptr;
		inline uint32_t         sPresentQueueIdx = 0;
		inline bool             sHasDedicatedPresQ = false;
		inline VkPhysicalDeviceMemoryProperties sMemProps = {};
		inline bool             sHasMemProps   = false;
		inline bool             sDevFnsLoaded  = false;

		// Single real swapchain + virtual offscreen images handed to DXVK / ReShade / RTSS / Steam
		inline VkSwapchainKHR       sRealSc       = 0;
		inline uint32_t             sScW = 0, sScH = 0, sScFmt = 0, sVirtFmt = 0, sRealPm = 2u, sPreferredPm = 2u;
		inline std::vector<VkImage> sRealImgs;
		inline std::vector<VkImage> sVirtImgs;
		inline std::vector<VkDeviceMemory> sVirtMems;
		inline uint32_t             sVirtCursor   = 0;
		inline volatile LONG        sSwapActive   = 0;
		inline volatile LONG        sPacerOwnsSwap = 0;
		inline volatile LONG        sSwapError = 0;	// non-zero negative VkResult (OUT_OF_DATE / SURFACE_LOST / FULL_SCREEN_LOST / DEVICE_LOST)

		// Passthrough blit resources (used when FG OFF / menus / ReShade menu / VS menu)
		static constexpr uint32_t kPassSlots = 4;
		inline VkCommandPool   sPassPool = 0;
		inline VkCommandBuffer sPassCmd[kPassSlots] = {};
		inline VkSemaphore     sPassAvailSem[kPassSlots] = {};
		inline VkSemaphore     sPassDoneSem[kPassSlots] = {};
		inline VkSemaphore     sPassFenceSem[kPassSlots] = {};
		inline VkFence         sPassFence[kPassSlots] = {};
		inline uint32_t        sPassCursor = 0;

		// Decoupled FG pacer blit resources (used when FG ON in 3D gameplay)
		static constexpr uint32_t kFgSlots = 3;
		inline VkCommandPool   sFgPool = 0;
		inline VkCommandBuffer sFgCmd[kFgSlots] = {};
		inline VkSemaphore     sFgAvailSem[kFgSlots] = {};
		inline VkSemaphore     sFgDoneSem[kFgSlots] = {};
		inline VkFence         sFgFence[kFgSlots] = {};
		inline uint32_t        sFgCursor = 0;

		// Imported 5x4 zero-copy VRAM bundle images from 64-bit NvrDlssHelper.exe
		inline NvrDlssShared*          sShared = nullptr;
		inline NvrDlssShared*          sAttachFailedShared = nullptr;
		inline ID3D9NvrExtSharedFence* sOutputFence = nullptr;
		inline ImportedImg             sBundleImgs[NVR_DLSS_FG_BUNDLE_SLOTS][NVR_DLSS_FG_MAX_BUNDLE_FRAMES] = {};
		inline volatile LONG           sBundlesReady = 0;
		inline HANDLE                  sPacerThread = nullptr;
		inline volatile LONG           sStopPacer = 0;

		inline uint64_t AtomicLoad64(const volatile uint64_t* p) {
			return (uint64_t)InterlockedCompareExchange64(const_cast<volatile LONG64*>(reinterpret_cast<const volatile LONG64*>(p)), 0, 0);
		}

		inline void RecreateSemaphore(VkDevice dev, VkSemaphore& sem) {
			if (!dev || !sDevFnsLoaded) return;
			if (sem) { sFn.DestroySemaphore(dev, sem, nullptr); sem = 0; }
			VkSemaphoreCreateInfo sci = { 9u, nullptr, 0u };
			sFn.CreateSemaphore(dev, &sci, nullptr, &sem);
		}

		inline int64_t NowQpc() { LARGE_INTEGER t = {}; QueryPerformanceCounter(&t); return t.QuadPart; }
		inline double QpcToMs(int64_t d) { return sQpcFreq.QuadPart ? ((double)d * 1000.0 / (double)sQpcFreq.QuadPart) : 0.0; }
		inline int64_t MsToQpc(double ms) { return sQpcFreq.QuadPart ? (int64_t)(ms * (double)sQpcFreq.QuadPart / 1000.0) : 0; }

		inline void EnsureLocks() {
			if (!sLocksInit) {
				sLocksInit = true;
				InitializeCriticalSection(&sQueueLock);
				InitializeCriticalSection(&sPresentQueueLock);
				InitializeCriticalSection(&sSwapLock);
				InitializeCriticalSection(&sHelperLock);
				QueryPerformanceFrequency(&sQpcFreq);
			}
		}

		inline int32_t FindMemType(uint32_t bits, VkFlags flags) {
			for (uint32_t i = 0; i < sMemProps.memoryTypeCount; ++i)
				if ((bits & (1u << i)) && (sMemProps.memoryTypes[i].propertyFlags & flags) == flags) return (int32_t)i;
			for (uint32_t i = 0; i < sMemProps.memoryTypeCount; ++i)
				if (bits & (1u << i)) return (int32_t)i;
			return -1;
		}

		inline void EnsureMemProps() {
			if (sHasMemProps || !sOrigIcdGipa || !sIcdInst) return;
			if (!sIcdPhys) {
				auto ep = reinterpret_cast<PfnEnumPhys>(sOrigIcdGipa(sIcdInst, "vkEnumeratePhysicalDevices"));
				if (ep) {
					uint32_t cnt = 1;
					ep(sIcdInst, &cnt, &sIcdPhys);
				}
			}
			if (sIcdPhys) {
				auto gmp = reinterpret_cast<PfnGetPhysMem>(sOrigIcdGipa(sIcdInst, "vkGetPhysicalDeviceMemoryProperties"));
				if (gmp) {
					gmp(sIcdPhys, &sMemProps);
					sHasMemProps = (sMemProps.memoryTypeCount > 0);
				}
			}
		}

		inline bool EnsureDevFns(VkDevice dev) {
			if (sDevFnsLoaded) return true;
			if (!sOrigIcdGdpa || !dev) return false;
			auto ld = [&](auto& dst, const char* name) {
				dst = reinterpret_cast<std::remove_reference_t<decltype(dst)>>(sOrigIcdGdpa(dev, name));
			};
			ld(sOrigDevWaitIdle, "vkDeviceWaitIdle");
			ld(sOrigQueueWaitIdle, "vkQueueWaitIdle");
			if (!sOrigAcqNext)      ld(sOrigAcqNext, "vkAcquireNextImageKHR");
			if (!sOrigQueueSubmit)  ld(sOrigQueueSubmit, "vkQueueSubmit");
			if (!sOrigQueuePresent) ld(sOrigQueuePresent, "vkQueuePresentKHR");
			if (!sOrigGetScImgs)    ld(sOrigGetScImgs, "vkGetSwapchainImagesKHR");
			ld(sFn.CreateImage, "vkCreateImage");
			ld(sFn.DestroyImage, "vkDestroyImage");
			ld(sFn.GetImageMemoryRequirements, "vkGetImageMemoryRequirements");
			ld(sFn.GetMemoryWin32HandlePropertiesKHR, "vkGetMemoryWin32HandlePropertiesKHR");
			ld(sFn.AllocateMemory, "vkAllocateMemory");
			ld(sFn.FreeMemory, "vkFreeMemory");
			ld(sFn.BindImageMemory, "vkBindImageMemory");
			ld(sFn.CreateSemaphore, "vkCreateSemaphore");
			ld(sFn.DestroySemaphore, "vkDestroySemaphore");
			ld(sFn.CreateFence, "vkCreateFence");
			ld(sFn.DestroyFence, "vkDestroyFence");
			ld(sFn.WaitForFences, "vkWaitForFences");
			ld(sFn.ResetFences, "vkResetFences");
			ld(sFn.CreateCommandPool, "vkCreateCommandPool");
			ld(sFn.DestroyCommandPool, "vkDestroyCommandPool");
			ld(sFn.AllocateCommandBuffers, "vkAllocateCommandBuffers");
			ld(sFn.ResetCommandBuffer, "vkResetCommandBuffer");
			ld(sFn.BeginCommandBuffer, "vkBeginCommandBuffer");
			ld(sFn.EndCommandBuffer, "vkEndCommandBuffer");
			ld(sFn.CmdPipelineBarrier, "vkCmdPipelineBarrier");
			ld(sFn.CmdCopyImage, "vkCmdCopyImage");
			ld(sFn.CmdBlitImage, "vkCmdBlitImage");
			sDevFnsLoaded = sFn.CreateImage && sFn.AllocateMemory && sFn.BindImageMemory &&
				sFn.CreateCommandPool && sFn.AllocateCommandBuffers && sFn.CmdBlitImage &&
				sFn.CreateSemaphore && sFn.CreateFence && sFn.WaitForFences && sFn.ResetFences;
			return sDevFnsLoaded;
		}

		inline void EnsurePoolsAndSync(VkDevice dev) {
			if (sPassPool && sFgPool) return;
			VkSemaphoreCreateInfo sci = { 9u, nullptr, 0u };
			VkFenceCreateInfo fci = { 8u, nullptr, 0x01u }; // SIGNALED_BIT
			if (!sPassPool) {
				VkCommandPoolCreateInfo pci = { 39u, nullptr, 0x02u, sQueueFam };
				if (sFn.CreateCommandPool(dev, &pci, nullptr, &sPassPool) == VK_SUCCESS) {
					VkCommandBufferAllocateInfo cbai = { 40u, nullptr, sPassPool, 0u, kPassSlots };
					sFn.AllocateCommandBuffers(dev, &cbai, sPassCmd);
					for (uint32_t i = 0; i < kPassSlots; ++i) {
						sFn.CreateSemaphore(dev, &sci, nullptr, &sPassAvailSem[i]);
						sFn.CreateSemaphore(dev, &sci, nullptr, &sPassDoneSem[i]);
						sFn.CreateSemaphore(dev, &sci, nullptr, &sPassFenceSem[i]);
						sFn.CreateFence(dev, &fci, nullptr, &sPassFence[i]);
					}
				}
			}
			if (!sFgPool) {
				VkCommandPoolCreateInfo pci = { 39u, nullptr, 0x02u, sQueueFam };
				if (sFn.CreateCommandPool(dev, &pci, nullptr, &sFgPool) == VK_SUCCESS) {
					VkCommandBufferAllocateInfo cbai = { 40u, nullptr, sFgPool, 0u, kFgSlots };
					sFn.AllocateCommandBuffers(dev, &cbai, sFgCmd);
					for (uint32_t i = 0; i < kFgSlots; ++i) {
						sFn.CreateSemaphore(dev, &sci, nullptr, &sFgAvailSem[i]);
						sFn.CreateSemaphore(dev, &sci, nullptr, &sFgDoneSem[i]);
						sFn.CreateFence(dev, &fci, nullptr, &sFgFence[i]);
					}
				}
			}
		}

		inline void DestroyVirtualImages(VkDevice dev) {
			for (size_t i = 0; i < sVirtImgs.size(); ++i) {
				if (sVirtImgs[i]) sFn.DestroyImage(dev, sVirtImgs[i], nullptr);
				if (i < sVirtMems.size() && sVirtMems[i]) sFn.FreeMemory(dev, sVirtMems[i], nullptr);
			}
			sVirtImgs.clear();
			sVirtMems.clear();
			sRealImgs.clear();
		}

		inline bool ImportBundleImage(NvrDlssImageDesc& desc, ImportedImg& out) {
			// Atomically consume the duplicated NT handle so it can never be double-closed on retry or Stop().
			HANDLE ntHandle = (HANDLE)(uintptr_t)(uint64_t)InterlockedExchange64(reinterpret_cast<volatile LONG64*>(&desc.handle), 0);
			if (!ntHandle || !desc.width || !desc.height || !sIcdDev) {
				if (ntHandle) CloseHandle(ntHandle);
				return false;
			}
			const uint32_t handleType = desc.handleType ? desc.handleType : 0x00000008u; // D3D11_TEXTURE_BIT

			VkExternalMemoryImageCreateInfo emi = { 1000072001u, nullptr, handleType };
			VkImageCreateInfo ici = {};
			ici.sType = 14u;
			ici.pNext = &emi;
			ici.imageType = 1u;
			ici.format = desc.vkFormat ? desc.vkFormat : VK_FORMAT_B8G8R8A8_UNORM;
			ici.extent = { desc.width, desc.height, 1u };
			ici.mipLevels = 1u;
			ici.arrayLayers = 1u;
			ici.samples = 1u;
			ici.tiling = 0u;
			ici.usage = 0x01u | 0x02u | 0x04u | 0x10u;
			ici.sharingMode = 0u;
			ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

			if (sFn.CreateImage(sIcdDev, &ici, nullptr, &out.image) != VK_SUCCESS) {
				CloseHandle(ntHandle);
				return false;
			}
			VkMemoryRequirements mr = {};
			sFn.GetImageMemoryRequirements(sIcdDev, out.image, &mr);
			uint32_t validBits = mr.memoryTypeBits;
			if (sFn.GetMemoryWin32HandlePropertiesKHR) {
				VkMemoryWin32HandlePropertiesKHR hp = { 1000073002u, nullptr, 0 }; // VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR
				if (sFn.GetMemoryWin32HandlePropertiesKHR(sIcdDev, handleType, ntHandle, &hp) == VK_SUCCESS && hp.memoryTypeBits != 0) {
					validBits &= hp.memoryTypeBits;
				}
			}
			int32_t mt = FindMemType(validBits, 0x01u);
			if (mt < 0) {
				CloseHandle(ntHandle);
				sFn.DestroyImage(sIcdDev, out.image, nullptr);
				out.image = 0;
				return false;
			}
			VkMemoryDedicatedAllocateInfo ded = { 1000127001u, nullptr, out.image, 0 };
			VkImportMemoryWin32HandleInfoKHR imp = { 1000073000u, &ded, handleType, ntHandle, nullptr };
			VkMemoryAllocateInfo mai = { 5u, &imp, mr.size, (uint32_t)mt };
			VkResult vr = sFn.AllocateMemory(sIcdDev, &mai, nullptr, &out.memory);
			CloseHandle(ntHandle);
			if (vr != VK_SUCCESS) {
				sFn.DestroyImage(sIcdDev, out.image, nullptr);
				out.image = 0;
				return false;
			}
			if (sFn.BindImageMemory(sIcdDev, out.image, out.memory, 0) != VK_SUCCESS) {
				sFn.FreeMemory(sIcdDev, out.memory, nullptr);
				sFn.DestroyImage(sIcdDev, out.image, nullptr);
				out.image = 0; out.memory = 0;
				return false;
			}
			out.width = desc.width;
			out.height = desc.height;
			out.format = ici.format;
			return true;
		}

		inline void ReleaseBundleImages() {
			InterlockedExchange(&sBundlesReady, 0);
			if (sIcdDev && sDevFnsLoaded) {
				bool allDone = true;
				for (uint32_t i = 0; i < kFgSlots; ++i) {
					if (sFgFence[i] && sFn.WaitForFences(sIcdDev, 1, &sFgFence[i], VK_TRUE, 1500ull * 1000 * 1000) != VK_SUCCESS) {
						allDone = false;
					}
				}
				if (!allDone) {
					VkQueue fgQ = sPresentQueue ? sPresentQueue : sGraphicsQueue;
					CRITICAL_SECTION* fgLock = (fgQ == sPresentQueue) ? &sPresentQueueLock : &sQueueLock;
					if (fgQ && sOrigQueueWaitIdle) {
						EnterCriticalSection(fgLock);
						sOrigQueueWaitIdle(fgQ);
						LeaveCriticalSection(fgLock);
					}
				}
				for (uint32_t b = 0; b < NVR_DLSS_FG_BUNDLE_SLOTS; ++b) {
					for (uint32_t f = 0; f < NVR_DLSS_FG_MAX_BUNDLE_FRAMES; ++f) {
						if (sBundleImgs[b][f].image)  { sFn.DestroyImage(sIcdDev, sBundleImgs[b][f].image, nullptr); sBundleImgs[b][f].image = 0; }
						if (sBundleImgs[b][f].memory) { sFn.FreeMemory(sIcdDev, sBundleImgs[b][f].memory, nullptr);  sBundleImgs[b][f].memory = 0; }
					}
				}
			}
		}

		// ---- Decoupled 120 / 180 / 240 Hz G-SYNC pacing thread on FalloutNV.exe's ONE real VkSwapchainKHR ----
		inline DWORD WINAPI PacerThreadProc(LPVOID) {
			timeBeginPeriod(1);
			SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);

			uint64_t curSeq = 0;
			uint32_t curSlot = 0;
			uint32_t curCount = 0;
			uint32_t curFrameIdx = 0;
			int64_t  nextFlipQpc = 0;
			bool     primedReserve = false;
			uint32_t lastPacing = 0xFFFFFFFFu;
			double   starveRunMs = 0.0;

			uint32_t scanUs[128] = {};
			uint32_t scanCount = 0;
			int64_t  lastPresentQpc = 0;
			int64_t  lastLogQpc = NowQpc();
			double   sumSemWaitMs = 0.0, sumAcqMs = 0.0, sumPresMs = 0.0, sumBlitGpuMs = 0.0, maxBlitGpuMs = 0.0, sumQBehind = 0.0;
			double   emaBlitGpuMs = 0.8;
			uint32_t semWaitCnt = 0, presCnt = 0, bundleCnt = 0, skippedBundles = 0, disabledBundles = 0;

			auto releaseOwnership = [&]() {
				if (InterlockedCompareExchange(&sPacerOwnsSwap, 0, 0) != 0) {
					EnterCriticalSection(&sSwapLock);
					if (sIcdDev && sDevFnsLoaded) {
						bool allDone = true;
						for (uint32_t i = 0; i < kFgSlots; ++i) {
							if (sFgFence[i] && sFn.WaitForFences(sIcdDev, 1, &sFgFence[i], VK_TRUE, 500ull * 1000 * 1000) != VK_SUCCESS) allDone = false;
						}
						if (!allDone) {
							VkQueue fgQ = sPresentQueue ? sPresentQueue : sGraphicsQueue;
							CRITICAL_SECTION* fgLock = (fgQ == sPresentQueue) ? &sPresentQueueLock : &sQueueLock;
							if (fgQ && sOrigQueueWaitIdle) {
								EnterCriticalSection(fgLock);
								sOrigQueueWaitIdle(fgQ);
								LeaveCriticalSection(fgLock);
							}
						}
					}
					InterlockedExchange(&sPacerOwnsSwap, 0);
					LeaveCriticalSection(&sSwapLock);
				}
				if (sShared) {
					sShared->fgOverlayReady = 0;
					sShared->fgVkActiveSlot = -1;
				}
				nextFlipQpc = 0;
				lastPresentQpc = 0;
				curFrameIdx = curCount;
				primedReserve = false;
			};

			while (!InterlockedCompareExchange(&sStopPacer, 0, 0)) {
				NvrDlssShared* sh = sShared;
				ID3D9NvrExtSharedFence* fence = sOutputFence;
				if (!sh || sh->quit || !fence || !InterlockedCompareExchange(&sBundlesReady, 0, 0) ||
					!InterlockedCompareExchange(&sSwapActive, 0, 0) || InterlockedCompareExchange(&sSwapError, 0, 0) < 0 ||
					(!sPresentQueue && !sGraphicsQueue)) {
					releaseOwnership();
					Sleep(8);
					continue;
				}

				// Tell 64-bit helper presenter to stay permanently suppressed while our native single-swapchain G-SYNC proxy is live!
				const bool wantMode = (sh->fgOverlayMode != 0);
				sh->fgVkPresenterActive = 1u;
				const bool wantShow = wantMode && (sh->fgOverlayActive != 0);
				if (!wantShow) {
					releaseOwnership();
					Sleep(4);
					continue;
				}

				const uint32_t packed = sh->fgPresentMode;
				const uint32_t pacing = (std::min)((packed >> 8) & 0xFFu, 2u);
				if (pacing != lastPacing) {
					lastPacing = pacing;
					primedReserve = false;
					starveRunMs = 0.0;
				}

				UINT64 gpuCompleted = 0;
				fence->GetCompletedValue(&gpuCompleted);

				const double emaRealMs = sh->fgVkEmaRealUs ? ((double)sh->fgVkEmaRealUs / 1000.0) : 16.67;
				uint32_t readyCount = 0;
				uint64_t nextReadySeq = UINT64_MAX;
				uint32_t nextReadySlot = 0, nextReadyFrames = 0, nextReadyDis = 0;
				uint64_t newestReadySeq = 0;
				uint32_t newestReadySlot = 0, newestReadyFrames = 0, newestReadyDis = 0;
				uint64_t oldestPendingGpuVal = UINT64_MAX;

				for (uint32_t i = 0; i < NVR_DLSS_FG_BUNDLE_SLOTS; ++i) {
					const uint64_t bSeq = AtomicLoad64(&sh->fgVkSlots[i].seq);
					MemoryBarrier();
					if (bSeq == 0 || bSeq <= curSeq) continue;
					const uint32_t bFc = sh->fgVkSlots[i].frameCount;
					const uint64_t bGpu = AtomicLoad64(&sh->fgVkSlots[i].gpuDoneValue);
					const uint32_t bDis = sh->fgVkSlots[i].disabled;
					MemoryBarrier();
					if (AtomicLoad64(&sh->fgVkSlots[i].seq) != bSeq || bFc == 0) continue;
					if (bGpu <= gpuCompleted) {
						readyCount++;
						if (bSeq < nextReadySeq) { nextReadySeq = bSeq; nextReadySlot = i; nextReadyFrames = bFc; nextReadyDis = bDis; }
						if (bSeq > newestReadySeq) { newestReadySeq = bSeq; newestReadySlot = i; newestReadyFrames = bFc; newestReadyDis = bDis; }
					} else if (bGpu < oldestPendingGpuVal) {
						oldestPendingGpuVal = bGpu;
					}
				}

				if (pacing == 2u && !primedReserve && curFrameIdx >= curCount) {
					if (readyCount >= 2u) {
						primedReserve = true;
						starveRunMs = 0.0;
					} else if (readyCount == 1u && oldestPendingGpuVal != UINT64_MAX) {
						Sleep(1);
						continue;
					}
				}

				const bool catastrophic = (readyCount >= (NVR_DLSS_FG_BUNDLE_SLOTS - 1u));
				const bool needNextBundle = (curFrameIdx >= curCount) || catastrophic;
				bool pickedNewBundle = false;
				if (needNextBundle) {
					if (readyCount == 0) {
						const int64_t sw0 = NowQpc();
						if (oldestPendingGpuVal != UINT64_MAX) {
							for (int spin = 0; spin < 12; ++spin) {
								UINT64 v = 0;
								if (SUCCEEDED(fence->GetCompletedValue(&v)) && v >= oldestPendingGpuVal) break;
								const double toDue = (nextFlipQpc > 0) ? QpcToMs(nextFlipQpc - NowQpc()) : 0.0;
								if (toDue > 1.5) Sleep(1);
								else YieldProcessor();
								if (InterlockedCompareExchange(&sStopPacer, 0, 0) || sh->fgOverlayActive == 0) break;
							}
							const double wMs = QpcToMs(NowQpc() - sw0);
							sumSemWaitMs += wMs; semWaitCnt++; starveRunMs += wMs;
						} else {
							Sleep(1);
							starveRunMs += QpcToMs(NowQpc() - sw0);
						}
						if (pacing == 2u && starveRunMs >= 12.0) primedReserve = false;
						continue;
					}
					starveRunMs = 0.0;
					const uint64_t pickSeq = catastrophic ? newestReadySeq : nextReadySeq;
					const uint32_t pickSlot = catastrophic ? newestReadySlot : nextReadySlot;
					const uint32_t pickFrames = catastrophic ? newestReadyFrames : nextReadyFrames;
					const uint32_t pickDis = catastrophic ? newestReadyDis : nextReadyDis;
					// Publish fgVkActiveSlot first, then re-verify seq wasn't reclaimed by ReserveBundleSlot in between!
					sh->fgVkActiveSlot = (int32_t)pickSlot;
					MemoryBarrier();
					if (AtomicLoad64(&sh->fgVkSlots[pickSlot].seq) != pickSeq) {
						sh->fgVkActiveSlot = -1;
						continue;
					}
					if (curSeq > 0 && pickSeq > curSeq + 1) skippedBundles += (uint32_t)(pickSeq - curSeq - 1);
					else if (catastrophic && curFrameIdx < curCount) skippedBundles++;
					curSeq = pickSeq;
					curSlot = pickSlot;
					curCount = (std::min)(pickFrames, (uint32_t)NVR_DLSS_FG_MAX_BUNDLE_FRAMES);
					curFrameIdx = 0;
					InterlockedExchange(reinterpret_cast<volatile LONG*>(&sh->fgConsumedSeqLo), (LONG)(uint32_t)curSeq);
					bundleCnt++;
					if (pickDis != 0) disabledBundles++;
					pickedNewBundle = true;
				}

				const uint32_t queuedBehind = (readyCount > (pickedNewBundle ? 1u : 0u)) ? (readyCount - (pickedNewBundle ? 1u : 0u)) : 0u;
				sumQBehind += (double)queuedBehind;

				double stepMs = std::clamp(emaRealMs / (double)(std::max)(curCount, 1u), 2.0, 33.3);
				if (pacing == 0u) {
					if (queuedBehind == 0u) stepMs *= 1.005;
					else if (queuedBehind == 1u) stepMs *= 0.92;
					else if (queuedBehind == 2u) stepMs *= 0.86;
					else stepMs *= 0.82;
				} else if (pacing == 1u) {
					if (queuedBehind == 0u) stepMs *= 1.03;
					else if (queuedBehind == 1u) stepMs *= 0.96;
					else if (queuedBehind == 2u) stepMs *= 0.91;
					else stepMs *= 0.87;
				} else {
					if (queuedBehind == 0u) stepMs *= 1.05;
					else if (queuedBehind == 1u) stepMs *= 1.00;
					else if (queuedBehind == 2u) stepMs *= 0.94;
					else stepMs *= 0.89;
				}
				// Keep 2x/3x catch-up smoothly below 240Hz ceiling (~220Hz max on 3x) while keeping qAvg ultra-low!
				if (curCount <= 3u && stepMs < 4.55) stepMs = 4.55;

				const int64_t stepQpc = MsToQpc(stepMs);
				const int64_t now0 = NowQpc();
				if (nextFlipQpc == 0) {
					nextFlipQpc = now0;
				} else {
					while (true) {
						const int64_t cur = NowQpc();
						if (cur >= nextFlipQpc) break;
						const double remMs = QpcToMs(nextFlipQpc - cur);
						if (remMs > 1.3) Sleep(1);
						else YieldProcessor();
						if (InterlockedCompareExchange(&sStopPacer, 0, 0) || sh->fgOverlayActive == 0) break;
					}
				}
				if (InterlockedCompareExchange(&sStopPacer, 0, 0) || sh->fgOverlayActive == 0) {
					releaseOwnership();
					continue;
				}

				// Take exclusive ownership of the ONE real VkSwapchainKHR and scan out on our dedicated hardware VkQueue!
				EnterCriticalSection(&sSwapLock);
				if (!InterlockedCompareExchange(&sSwapActive, 0, 0) || !sRealSc || sRealImgs.empty()) {
					LeaveCriticalSection(&sSwapLock);
					releaseOwnership();
					Sleep(4);
					continue;
				}
				if (InterlockedCompareExchange(&sPacerOwnsSwap, 1, 0) == 0) {
					// Drain any in-flight passthrough blits on DXVK's graphics queue before our dedicated present queue takes over.
					for (uint32_t i = 0; i < kPassSlots; ++i) {
						if (sPassFence[i]) sFn.WaitForFences(sIcdDev, 1, &sPassFence[i], VK_TRUE, 100ull * 1000 * 1000);
					}
					sh->fgOverlayReady = 1;
				}

				VkQueue fgQ = sPresentQueue ? sPresentQueue : sGraphicsQueue;
				CRITICAL_SECTION* fgLock = (fgQ == sPresentQueue) ? &sPresentQueueLock : &sQueueLock;

				const ImportedImg& src = sBundleImgs[curSlot][curFrameIdx];
				if (!src.image) {
					LeaveCriticalSection(&sSwapLock);
					Sleep(2);
					continue;
				}
				const uint32_t fi = sFgCursor % kFgSlots;
				const int64_t t0 = NowQpc();
				if (sFn.WaitForFences(sIcdDev, 1, &sFgFence[fi], VK_TRUE, 100ull * 1000 * 1000) != VK_SUCCESS) {
					LeaveCriticalSection(&sSwapLock);
					Sleep(2);
					continue;
				}
				sFgCursor++;
				uint32_t realIdx = 0;
				VkResult ar = sOrigAcqNext(sIcdDev, sRealSc, 100ull * 1000 * 1000, sFgAvailSem[fi], 0, &realIdx);
				const int64_t t1 = NowQpc();

				bool okPres = false;
				VkResult swapErr = (ar < 0) ? ar : VK_SUCCESS;
				int64_t t2 = t1;
				int64_t gpuDoneQpc = t1;
				if ((ar == VK_SUCCESS || ar == VK_SUBOPTIMAL_KHR) && realIdx < sRealImgs.size()) {
					sFn.ResetFences(sIcdDev, 1, &sFgFence[fi]);
					VkCommandBuffer cmd = sFgCmd[fi];
					sFn.ResetCommandBuffer(cmd, 0);
					VkCommandBufferBeginInfo bi = { 42u, nullptr, 0x01u, nullptr };
					sFn.BeginCommandBuffer(cmd, &bi);

					VkImageMemoryBarrier pre[2] = {};
					pre[0].sType = 45u; pre[0].srcAccessMask = 0x00018000u; pre[0].dstAccessMask = 0x00000800u;
					pre[0].oldLayout = VK_IMAGE_LAYOUT_GENERAL; pre[0].newLayout = VK_IMAGE_LAYOUT_GENERAL;
					pre[0].srcQueueFamilyIndex = pre[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
					pre[0].image = src.image; pre[0].subresourceRange = { 1u, 0, 1, 0, 1 };

					pre[1].sType = 45u; pre[1].srcAccessMask = 0; pre[1].dstAccessMask = 0x00001000u;
					pre[1].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; pre[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
					pre[1].srcQueueFamilyIndex = pre[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
					pre[1].image = sRealImgs[realIdx]; pre[1].subresourceRange = { 1u, 0, 1, 0, 1 };
					sFn.CmdPipelineBarrier(cmd, 0x00010000u, 0x00001000u, 0, 0, nullptr, 0, nullptr, 2, pre);

					if (sFn.CmdCopyImage && src.width == sScW && src.height == sScH && src.format == sScFmt) {
						VkImageCopy cp = {};
						cp.srcSubresource = { 1u, 0, 0, 1 };
						cp.dstSubresource = { 1u, 0, 0, 1 };
						cp.extent = { sScW, sScH, 1u };
						sFn.CmdCopyImage(cmd, src.image, VK_IMAGE_LAYOUT_GENERAL, sRealImgs[realIdx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cp);
					} else {
						VkImageBlit blit = {};
						blit.srcSubresource = { 1u, 0, 0, 1 };
						blit.srcOffsets[1] = { (int32_t)src.width, (int32_t)src.height, 1 };
						blit.dstSubresource = { 1u, 0, 0, 1 };
						blit.dstOffsets[1] = { (int32_t)sScW, (int32_t)sScH, 1 };
						sFn.CmdBlitImage(cmd, src.image, VK_IMAGE_LAYOUT_GENERAL, sRealImgs[realIdx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, 0u);
					}

					VkImageMemoryBarrier post = pre[1];
					post.srcAccessMask = 0x00001000u; post.dstAccessMask = 0;
					post.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; post.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
					sFn.CmdPipelineBarrier(cmd, 0x00001000u, 0x00002000u, 0, 0, nullptr, 0, nullptr, 1, &post);
					sFn.EndCommandBuffer(cmd);

					const VkFlags ws = 0x00001000u;
					VkSubmitInfo si = { 4u, nullptr, 1u, &sFgAvailSem[fi], &ws, 1u, &cmd, 1u, &sFgDoneSem[fi] };
					VkPresentInfoKHR pi = { 1000001001u, nullptr, 1u, &sFgDoneSem[fi], 1u, &sRealSc, &realIdx, nullptr };

					EnterCriticalSection(fgLock);
					VkResult sr = sOrigQueueSubmit(fgQ, 1, &si, sFgFence[fi]);
					VkResult pr = (sr == VK_SUCCESS) ? sOrigQueuePresent(fgQ, &pi) : sr;
					LeaveCriticalSection(fgLock);
					t2 = NowQpc();
					if (pr < 0) swapErr = pr;
					okPres = (sr == VK_SUCCESS) && (pr == VK_SUCCESS || pr == VK_SUBOPTIMAL_KHR);
					if (sr == VK_SUCCESS) {
						// Wait for our 0.3ms blit to complete on the dedicated present queue:
						// guarantees <=1 present in flight (zero back-to-back 240Hz GPU bursts) and captures TRUE GPU flip cadence!
						if (sFn.WaitForFences(sIcdDev, 1, &sFgFence[fi], VK_TRUE, 100ull * 1000 * 1000) == VK_SUCCESS && pr < 0) {
							// Present rejected the signaled done semaphore (e.g. OUT_OF_DATE): replace with a fresh unsignaled semaphore.
							RecreateSemaphore(sIcdDev, sFgDoneSem[fi]);
						}
						gpuDoneQpc = NowQpc();
					}
				}
				LeaveCriticalSection(&sSwapLock);

				if (swapErr < 0) {
					InterlockedExchange(&sSwapError, (LONG)swapErr);
					releaseOwnership();
					Sleep(4);
					continue;
				}
				if (!okPres) {
					Sleep(2);
					continue;
				}
				const double blitGpuMs = QpcToMs(gpuDoneQpc - t1);
				if (blitGpuMs > 0.05 && blitGpuMs < 20.0) emaBlitGpuMs = emaBlitGpuMs * 0.85 + blitGpuMs * 0.15;
				sumAcqMs += QpcToMs(t1 - t0);
				sumPresMs += QpcToMs(t2 - t1);
				sumBlitGpuMs += blitGpuMs;
				if (blitGpuMs > maxBlitGpuMs) maxBlitGpuMs = blitGpuMs;
				presCnt++;

				// Schedule next flip from SUBMIT time (t1) so 3x ALWAYS drains at full 180 FPS (qAvg ~0.10-0.25, skipped=0!),
				// with a lightweight 2.5ms post-GPU floor that prevents back-to-back micro-bursts without ever starving 3x!
				const int64_t submitQpc = t1;
				const int64_t minNext = submitQpc + MsToQpc(stepMs * 0.90);
				const int64_t idealNext = (submitQpc > nextFlipQpc + MsToQpc(stepMs * 0.5))
					? (submitQpc + stepQpc)
					: (nextFlipQpc + stepQpc);
				const int64_t gpuFloor = gpuDoneQpc + MsToQpc(2.5);
				nextFlipQpc = (std::max)((std::max)(idealNext, minNext), gpuFloor);
				const int64_t flippedQpc = gpuDoneQpc;

				if (lastPresentQpc > 0) {
					const double dtUs = QpcToMs(flippedQpc - lastPresentQpc) * 1000.0;
					if (dtUs > 100.0 && dtUs < 100000.0) {
						scanUs[scanCount++ & 127u] = (uint32_t)dtUs;
						if ((scanCount & 31u) == 0) {
							const uint32_t n = (std::min)(scanCount, 128u);
							uint32_t sorted[128]; uint64_t sum = 0;
							for (uint32_t i = 0; i < n; ++i) { sorted[i] = scanUs[i]; sum += scanUs[i]; }
							std::sort(sorted, sorted + n);
							const double avgUs = (double)sum / (double)n;
							sh->fgPresentedFpsX10 = avgUs > 100.0 ? (uint32_t)(10000000.0 / avgUs + 0.5) : 0u;
							sh->fgPresentP99Us = sorted[(n * 99u) / 100u];
						}
					}
				}
				lastPresentQpc = flippedQpc;
				curFrameIdx++;

				if (presCnt >= 30 && QpcToMs(flippedQpc - lastLogQpc) >= 5000.0) {
					const uint32_t n = (std::min)(scanCount, 128u);
					uint32_t sorted[128] = {};
					for (uint32_t i = 0; i < n; ++i) sorted[i] = scanUs[i];
					if (n > 0) std::sort(sorted, sorted + n);
					const double minMs = n ? (sorted[0] / 1000.0) : 0.0;
					const double p50Ms = n ? (sorted[n / 2] / 1000.0) : 0.0;
					const double p99Ms = n ? (sorted[(n * 99u) / 100u] / 1000.0) : 0.0;
					const double peakHz = (minMs > 0.1) ? (1000.0 / minMs) : 0.0;
					Logger::Log("UNOFFICIAL VkSwapProxy [single-swapchain G-SYNC %ux%u dedQ=%u pm=%u pacing=%u]: gpuScan=%.1f FPS (min %.2f / p50 %.2f / p99 %.2f ms, peak %.0f Hz) | blitGpu=%.2fms (max %.2fms) semWait=%.2fms acq=%.2fms pres=%.2fms | emaReal=%.2fms qAvg=%.2f bundles=%u skipped=%u dis=%u",
						sScW, sScH, sHasDedicatedPresQ ? 1u : 0u, sRealPm, pacing,
						(double)sh->fgPresentedFpsX10 / 10.0, minMs, p50Ms, p99Ms, peakHz,
						presCnt ? (sumBlitGpuMs / presCnt) : 0.0, maxBlitGpuMs,
						semWaitCnt ? (sumSemWaitMs / semWaitCnt) : 0.0,
						presCnt ? (sumAcqMs / presCnt) : 0.0,
						presCnt ? (sumPresMs / presCnt) : 0.0,
						emaRealMs, presCnt ? (sumQBehind / presCnt) : 0.0,
						bundleCnt, skippedBundles, disabledBundles);
					lastLogQpc = flippedQpc;
					sumSemWaitMs = sumAcqMs = sumPresMs = sumBlitGpuMs = maxBlitGpuMs = sumQBehind = 0.0;
					semWaitCnt = presCnt = bundleCnt = skippedBundles = disabledBundles = 0;
				}
			}

			releaseOwnership();
			if (sShared) sShared->fgVkPresenterActive = 0u;
			timeEndPeriod(1);
			return 0;
		}

		// ---- ICD Hooked Device & Queue Functions (below ReShade32 / RTSSVkLayer32 / SteamOverlayVulkanLayer) ----
		inline void __stdcall HookedGetDevQueue(VkDevice dev, uint32_t fam, uint32_t idx, VkQueue* outQ) {
			sOrigGetDevQueue(dev, fam, idx, outQ);
			if (outQ && *outQ && fam == sQueueFam && idx == 0 && !sGraphicsQueue) {
				sGraphicsQueue = *outQ;
			}
		}

		inline void __stdcall HookedGetDevQueue2(VkDevice dev, const VkDeviceQueueInfo2* info, VkQueue* outQ) {
			sOrigGetDevQueue2(dev, info, outQ);
			if (outQ && *outQ && info && info->queueFamilyIndex == sQueueFam && info->queueIndex == 0 && !sGraphicsQueue) {
				sGraphicsQueue = *outQ;
			}
		}

		inline VkResult __stdcall HookedQueueSubmit(VkQueue q, uint32_t cnt, const VkSubmitInfo* si, VkFence f) {
			if (!sGraphicsQueue) sGraphicsQueue = q;
			EnterCriticalSection(&sQueueLock);
			VkResult r = sOrigQueueSubmit(q, cnt, si, f);
			LeaveCriticalSection(&sQueueLock);
			return r;
		}

		inline VkResult __stdcall HookedQueueSubmit2(VkQueue q, uint32_t cnt, const void* si, VkFence f) {
			if (!sGraphicsQueue) sGraphicsQueue = q;
			EnterCriticalSection(&sQueueLock);
			VkResult r = sOrigQueueSubmit2(q, cnt, si, f);
			LeaveCriticalSection(&sQueueLock);
			return r;
		}

		inline VkResult __stdcall HookedQueueWaitIdle(VkQueue q) {
			EnterCriticalSection(&sQueueLock);
			VkResult r = sOrigQueueWaitIdle(q);
			LeaveCriticalSection(&sQueueLock);
			return r;
		}

		inline VkResult __stdcall ProxyCreateSwapchainKHR(VkDevice dev, const VkSwapchainCreateInfoKHR* ci, const void* alloc, VkSwapchainKHR* outSc) {
			if (!ci || ci->imageExtent.width < 640 || ci->imageExtent.height < 480) {
				// If DXVK is retiring our active proxied swapchain during minimize/tiny resize, detach it cleanly first.
				if (ci && ci->oldSwapchain && ci->oldSwapchain == sRealSc) {
					EnterCriticalSection(&sSwapLock);
					InterlockedExchange(&sSwapActive, 0);
					InterlockedExchange(&sPacerOwnsSwap, 0);
					InterlockedExchange(&sSwapError, 0);
					if (sGraphicsQueue && sOrigQueueWaitIdle) { EnterCriticalSection(&sQueueLock); sOrigQueueWaitIdle(sGraphicsQueue); LeaveCriticalSection(&sQueueLock); }
					if (sPresentQueue && sOrigQueueWaitIdle) { EnterCriticalSection(&sPresentQueueLock); sOrigQueueWaitIdle(sPresentQueue); LeaveCriticalSection(&sPresentQueueLock); }
					DestroyVirtualImages(dev);
					sRealSc = 0;
					LeaveCriticalSection(&sSwapLock);
				}
				return sOrigCreateSc(dev, ci, alloc, outSc);
			}
			sIcdDev = dev;
			EnsureMemProps();
			if (!EnsureDevFns(dev) || !sHasMemProps) {
				return sOrigCreateSc(dev, ci, alloc, outSc);
			}

			EnterCriticalSection(&sSwapLock);
			InterlockedExchange(&sSwapActive, 0);
			InterlockedExchange(&sPacerOwnsSwap, 0);
			InterlockedExchange(&sSwapError, 0);
			if (sGraphicsQueue && sOrigQueueWaitIdle) {
				EnterCriticalSection(&sQueueLock);
				sOrigQueueWaitIdle(sGraphicsQueue);
				LeaveCriticalSection(&sQueueLock);
			}
			if (sPresentQueue && sOrigQueueWaitIdle) {
				EnterCriticalSection(&sPresentQueueLock);
				sOrigQueueWaitIdle(sPresentQueue);
				LeaveCriticalSection(&sPresentQueueLock);
			}
			DestroyVirtualImages(dev);
			sRealSc = 0;

			// Keep DXVK's native DCC-compressed BGRA8 format on sRealSc so BOTH Passthrough (60 Hz) and
			// FrameGen (120/180/240 Hz) use 100% pure DMA vkCmdCopyImage with NVIDIA hardware DCC active!
			// Use VK_PRESENT_MODE_FIFO_KHR (2 = G-SYNC + V-Sync ON, NVIDIA/BlurBusters G-SYNC gold standard):
			// below 240 Hz (60/120/180 Hz) G-SYNC scans out immediately with ZERO V-Sync latency, while any
			// transient <4.17ms frame on 3x waits cleanly for scanout completion instead of tearing/clobbering
			// the previous generated frame mid-scanout!
			VkSwapchainCreateInfoKHR ciMod = *ci;
			ciMod.imageUsage |= 0x00000002u; // VK_IMAGE_USAGE_TRANSFER_DST_BIT
			ciMod.presentMode = sPreferredPm; // 0=IMMEDIATE, 1=MAILBOX, 2=FIFO (G-SYNC + V-Sync ON default); set at boot to keep ReShade32 swapchain handle 100% intact
			const uint32_t chosenRealFmt = ci->imageFormat;
			VkResult vr = sOrigCreateSc(dev, &ciMod, alloc, outSc);
			if (vr != VK_SUCCESS || !outSc || !*outSc) {
				ciMod.presentMode = ci->presentMode;
				vr = sOrigCreateSc(dev, &ciMod, alloc, outSc);
			}
			if (vr != VK_SUCCESS || !outSc || !*outSc) {
				LeaveCriticalSection(&sSwapLock);
				return vr;
			}

			uint32_t realCnt = 0;
			sOrigGetScImgs(dev, *outSc, &realCnt, nullptr);
			sRealImgs.resize(realCnt);
			sOrigGetScImgs(dev, *outSc, &realCnt, sRealImgs.data());

			// Find optional VkImageFormatListCreateInfo (sType == 1000147000) when MUTABLE_FORMAT_BIT is set.
			VkImageFormatListCreateInfo fmtListCopy = {};
			std::vector<uint32_t> fmtVec;
			bool hasFmtList = false;
			if (ci->flags & 0x00000004u) { // VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR
				for (const auto* n = reinterpret_cast<const VkBaseInStructure*>(ci->pNext); n; n = n->pNext) {
					if (n->sType == 1000147000u) {
						const auto* fl = reinterpret_cast<const VkImageFormatListCreateInfo*>(n);
						if (fl->viewFormatCount > 0 && fl->pViewFormats) {
							fmtVec.assign(fl->pViewFormats, fl->pViewFormats + fl->viewFormatCount);
							fmtListCopy = { 1000147000u, nullptr, (uint32_t)fmtVec.size(), fmtVec.data() };
							hasFmtList = true;
						}
						break;
					}
				}
			}

			bool virtOk = (realCnt > 0);
			sVirtImgs.resize(realCnt, 0);
			sVirtMems.resize(realCnt, 0);
			for (uint32_t i = 0; i < realCnt && virtOk; ++i) {
				VkImageCreateInfo ici = {};
				ici.sType = 14u;
				ici.pNext = hasFmtList ? &fmtListCopy : nullptr;
				ici.flags = (ci->flags & 0x00000004u) ? 0x00000008u : 0u; // VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT
				ici.imageType = 1u;
				ici.format = ci->imageFormat;
				ici.extent = { ci->imageExtent.width, ci->imageExtent.height, 1u };
				ici.mipLevels = 1u;
				ici.arrayLayers = ci->imageArrayLayers ? ci->imageArrayLayers : 1u;
				ici.samples = 1u;
				ici.tiling = 0u;
				ici.usage = ci->imageUsage | 0x00000001u | 0x00000002u; // TRANSFER_SRC | TRANSFER_DST
				ici.sharingMode = 0u;
				ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

				if (sFn.CreateImage(dev, &ici, nullptr, &sVirtImgs[i]) != VK_SUCCESS) { virtOk = false; break; }
				VkMemoryRequirements mr = {};
				sFn.GetImageMemoryRequirements(dev, sVirtImgs[i], &mr);
				int32_t mt = FindMemType(mr.memoryTypeBits, 0x01u);
				if (mt < 0) { virtOk = false; break; }
				VkMemoryDedicatedAllocateInfo ded = { 1000127001u, nullptr, sVirtImgs[i], 0 };
				VkMemoryAllocateInfo mai = { 5u, &ded, mr.size, (uint32_t)mt };
				if (sFn.AllocateMemory(dev, &mai, nullptr, &sVirtMems[i]) != VK_SUCCESS ||
					sFn.BindImageMemory(dev, sVirtImgs[i], sVirtMems[i], 0) != VK_SUCCESS) {
					virtOk = false; break;
				}
			}

			if (!virtOk) {
				DestroyVirtualImages(dev);
				sRealSc = 0;
				LeaveCriticalSection(&sSwapLock);
				Logger::Log("UNOFFICIAL VkSwapProxy: failed to allocate virtual swapchain images; running native passthrough.");
				return vr;
			}

			EnsurePoolsAndSync(dev);
			sRealSc = *outSc;
			sRealPm = ciMod.presentMode;
			sScW = ci->imageExtent.width;
			sScH = ci->imageExtent.height;
			sScFmt = chosenRealFmt;
			sVirtFmt = ci->imageFormat;
			sVirtCursor = 0;
			InterlockedExchange(&sSwapActive, 1);
			LeaveCriticalSection(&sSwapLock);
			Logger::Log("UNOFFICIAL VkSwapProxy: single-swapchain virtual proxy ready (%ux%u, %u real fmt=%u / %u virtual fmt=%u, vkPm=%u -> realPm=%u)",
				sScW, sScH, realCnt, sScFmt, (uint32_t)sVirtImgs.size(), sVirtFmt, ci->presentMode, ciMod.presentMode);
			return vr;
		}

		inline void __stdcall ProxyDestroySwapchainKHR(VkDevice dev, VkSwapchainKHR sc, const void* alloc) {
			if (sc && sc == sRealSc) {
				EnterCriticalSection(&sSwapLock);
				InterlockedExchange(&sSwapActive, 0);
				InterlockedExchange(&sPacerOwnsSwap, 0);
				InterlockedExchange(&sSwapError, 0);
				if (sGraphicsQueue && sOrigQueueWaitIdle) {
					EnterCriticalSection(&sQueueLock);
					sOrigQueueWaitIdle(sGraphicsQueue);
					LeaveCriticalSection(&sQueueLock);
				}
				if (sPresentQueue && sOrigQueueWaitIdle) {
					EnterCriticalSection(&sPresentQueueLock);
					sOrigQueueWaitIdle(sPresentQueue);
					LeaveCriticalSection(&sPresentQueueLock);
				}
				DestroyVirtualImages(dev);
				sRealSc = 0;
				sOrigDestroySc(dev, sc, alloc);
				LeaveCriticalSection(&sSwapLock);
				return;
			}
			sOrigDestroySc(dev, sc, alloc);
		}

		inline VkResult __stdcall ProxyGetSwapchainImagesKHR(VkDevice dev, VkSwapchainKHR sc, uint32_t* cnt, VkImage* imgs) {
			if (sc && sc == sRealSc && !sVirtImgs.empty()) {
				const uint32_t n = (uint32_t)sVirtImgs.size();
				if (!imgs) { *cnt = n; return VK_SUCCESS; }
				const uint32_t copyN = (std::min)(*cnt, n);
				memcpy(imgs, sVirtImgs.data(), copyN * sizeof(VkImage));
				*cnt = copyN;
				return (copyN < n) ? 5 : VK_SUCCESS; // VK_INCOMPLETE = 5
			}
			return sOrigGetScImgs(dev, sc, cnt, imgs);
		}

		inline VkResult AcquireVirtualCommon(VkSemaphore sem, VkFence fence, uint32_t* outIdx) {
			const LONG err = InterlockedCompareExchange(&sSwapError, 0, 0);
			if (err < 0) return (VkResult)err;
			const uint32_t n = (uint32_t)sVirtImgs.size();
			if (!n) return VK_ERROR_OUT_OF_DATE_KHR;
			const uint32_t vi = (sVirtCursor++) % n;
			*outIdx = vi;
			if ((sem || fence) && sGraphicsQueue) {
				VkSubmitInfo si = { 4u, nullptr, 0, nullptr, nullptr, 0, nullptr, sem ? 1u : 0u, sem ? &sem : nullptr };
				EnterCriticalSection(&sQueueLock);
				sOrigQueueSubmit(sGraphicsQueue, 1, &si, fence);
				LeaveCriticalSection(&sQueueLock);
			}
			return VK_SUCCESS;
		}

		inline VkResult __stdcall ProxyAcquireNextImageKHR(VkDevice dev, VkSwapchainKHR sc, uint64_t timeout, VkSemaphore sem, VkFence fence, uint32_t* outIdx) {
			if (sc && sc == sRealSc && InterlockedCompareExchange(&sSwapActive, 0, 0) != 0) {
				return AcquireVirtualCommon(sem, fence, outIdx);
			}
			return sOrigAcqNext(dev, sc, timeout, sem, fence, outIdx);
		}

		inline VkResult __stdcall ProxyAcquireNextImage2KHR(VkDevice dev, const VkAcquireNextImageInfoKHR* info, uint32_t* outIdx) {
			if (info && info->swapchain && info->swapchain == sRealSc && InterlockedCompareExchange(&sSwapActive, 0, 0) != 0) {
				return AcquireVirtualCommon(info->semaphore, info->fence, outIdx);
			}
			return sOrigAcqNext2(dev, info, outIdx);
		}

		inline VkResult __stdcall ProxyWaitForPresent(VkDevice dev, VkSwapchainKHR sc, uint64_t pid, uint64_t timeout) {
			if (sc && sc == sRealSc && InterlockedCompareExchange(&sSwapActive, 0, 0) != 0) {
				return VK_SUCCESS;
			}
			return sOrigWaitPresent ? sOrigWaitPresent(dev, sc, pid, timeout) : VK_SUCCESS;
		}

		inline VkResult __stdcall ProxyWaitForPresent2(VkDevice dev, VkSwapchainKHR sc, const void* info) {
			if (sc && sc == sRealSc && InterlockedCompareExchange(&sSwapActive, 0, 0) != 0) {
				return VK_SUCCESS;
			}
			return sOrigWaitPresent2 ? sOrigWaitPresent2(dev, sc, info) : VK_SUCCESS;
		}

		inline VkResult __stdcall ProxyQueuePresentKHR(VkQueue q, const VkPresentInfoKHR* pi) {
			if (!sGraphicsQueue) sGraphicsQueue = q;
			if (!pi || pi->swapchainCount == 0 || !pi->pSwapchains || pi->pSwapchains[0] != sRealSc ||
				InterlockedCompareExchange(&sSwapActive, 0, 0) == 0) {
				EnterCriticalSection(&sQueueLock);
				VkResult r = sOrigQueuePresent(q, pi);
				LeaveCriticalSection(&sQueueLock);
				return r;
			}

			// Extract optional VkSwapchainPresentFenceInfoEXT (sType == 1000275001) so DXVK's present fence is ALWAYS signaled!
			VkFence dxvkFence = 0;
			for (const auto* n = reinterpret_cast<const VkBaseInStructure*>(pi->pNext); n; n = n->pNext) {
				if (n->sType == 1000275001u) {
					const auto* pf = reinterpret_cast<const VkSwapchainPresentFenceInfoEXT*>(n);
					if (pf->swapchainCount > 0 && pf->pFences) dxvkFence = pf->pFences[0];
					break;
				}
			}

			const uint32_t vi = pi->pImageIndices[0];
			const uint32_t waitCnt = pi->waitSemaphoreCount;
			VkFlags waitStages[16];
			const uint32_t clampedWait = (std::min)(waitCnt, 16u);
			for (uint32_t i = 0; i < clampedWait; ++i) waitStages[i] = 0x00010000u; // ALL_COMMANDS_BIT

			// Case B: Decoupled 120/180/240 Hz FG pacer owns the ONE real swapchain -> drain DXVK's wait semaphores & fence cleanly!
			const LONG swapErr = InterlockedCompareExchange(&sSwapError, 0, 0);
			if (InterlockedCompareExchange(&sPacerOwnsSwap, 0, 0) != 0 || swapErr < 0) {
				if (clampedWait > 0 || dxvkFence) {
					VkSubmitInfo si = { 4u, nullptr, clampedWait, clampedWait ? pi->pWaitSemaphores : nullptr,
						clampedWait ? waitStages : nullptr, 0, nullptr, 0, nullptr };
					EnterCriticalSection(&sQueueLock);
					sOrigQueueSubmit(q, 1, &si, dxvkFence);
					LeaveCriticalSection(&sQueueLock);
				}
				const VkResult res = (swapErr < 0) ? (VkResult)swapErr : VK_SUCCESS;
				if (pi->pResults) pi->pResults[0] = res;
				return res;
			}

			// Case A: Passthrough (FG OFF / menus / ReShade menu / VS menu) -> blit virtImg[vi] -> realSwapchain at 60 Hz G-SYNC!
			EnterCriticalSection(&sSwapLock);
			if (InterlockedCompareExchange(&sPacerOwnsSwap, 0, 0) != 0 || !sRealSc || vi >= sVirtImgs.size() || sRealImgs.empty()) {
				LeaveCriticalSection(&sSwapLock);
				if (clampedWait > 0 || dxvkFence) {
					VkSubmitInfo si = { 4u, nullptr, clampedWait, clampedWait ? pi->pWaitSemaphores : nullptr,
						clampedWait ? waitStages : nullptr, 0, nullptr, 0, nullptr };
					EnterCriticalSection(&sQueueLock);
					sOrigQueueSubmit(q, 1, &si, dxvkFence);
					LeaveCriticalSection(&sQueueLock);
				}
				if (pi->pResults) pi->pResults[0] = VK_SUCCESS;
				return VK_SUCCESS;
			}

			const uint32_t slot = sPassCursor % kPassSlots;
			if (sFn.WaitForFences(sIcdDev, 1, &sPassFence[slot], VK_TRUE, 250ull * 1000 * 1000) != VK_SUCCESS) {
				LeaveCriticalSection(&sSwapLock);
				if (clampedWait > 0 || dxvkFence) {
					VkSubmitInfo si = { 4u, nullptr, clampedWait, clampedWait ? pi->pWaitSemaphores : nullptr,
						clampedWait ? waitStages : nullptr, 0, nullptr, 0, nullptr };
					EnterCriticalSection(&sQueueLock);
					sOrigQueueSubmit(q, 1, &si, dxvkFence);
					LeaveCriticalSection(&sQueueLock);
				}
				if (pi->pResults) pi->pResults[0] = VK_SUCCESS;
				return VK_SUCCESS;
			}
			sPassCursor++;
			uint32_t realIdx = 0;
			VkResult ar = sOrigAcqNext(sIcdDev, sRealSc, 100ull * 1000 * 1000, sPassAvailSem[slot], 0, &realIdx);
			if ((ar != VK_SUCCESS && ar != VK_SUBOPTIMAL_KHR) || realIdx >= sRealImgs.size()) {
				LeaveCriticalSection(&sSwapLock);
				if (clampedWait > 0 || dxvkFence) {
					VkSubmitInfo si = { 4u, nullptr, clampedWait, clampedWait ? pi->pWaitSemaphores : nullptr,
						clampedWait ? waitStages : nullptr, 0, nullptr, 0, nullptr };
					EnterCriticalSection(&sQueueLock);
					sOrigQueueSubmit(q, 1, &si, dxvkFence);
					LeaveCriticalSection(&sQueueLock);
				}
				if (pi->pResults) pi->pResults[0] = ar;
				return ar;
			}

			sFn.ResetFences(sIcdDev, 1, &sPassFence[slot]);
			VkCommandBuffer cmd = sPassCmd[slot];
			sFn.ResetCommandBuffer(cmd, 0);
			VkCommandBufferBeginInfo bi = { 42u, nullptr, 0x01u, nullptr };
			sFn.BeginCommandBuffer(cmd, &bi);

			VkImageMemoryBarrier pre[2] = {};
			pre[0].sType = 45u; pre[0].srcAccessMask = 0x00018000u; pre[0].dstAccessMask = 0x00000800u;
			pre[0].oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR; pre[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
			pre[0].srcQueueFamilyIndex = pre[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			pre[0].image = sVirtImgs[vi]; pre[0].subresourceRange = { 1u, 0, 1, 0, 1 };

			pre[1].sType = 45u; pre[1].srcAccessMask = 0; pre[1].dstAccessMask = 0x00001000u;
			pre[1].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; pre[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
			pre[1].srcQueueFamilyIndex = pre[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			pre[1].image = sRealImgs[realIdx]; pre[1].subresourceRange = { 1u, 0, 1, 0, 1 };
			sFn.CmdPipelineBarrier(cmd, 0x00010000u, 0x00001000u, 0, 0, nullptr, 0, nullptr, 2, pre);

			if (sFn.CmdCopyImage && sVirtFmt == sScFmt) {
				VkImageCopy cp = {};
				cp.srcSubresource = { 1u, 0, 0, 1 };
				cp.dstSubresource = { 1u, 0, 0, 1 };
				cp.extent = { sScW, sScH, 1u };
				sFn.CmdCopyImage(cmd, sVirtImgs[vi], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, sRealImgs[realIdx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cp);
			} else {
				VkImageBlit blit = {};
				blit.srcSubresource = { 1u, 0, 0, 1 }; blit.srcOffsets[1] = { (int32_t)sScW, (int32_t)sScH, 1 };
				blit.dstSubresource = { 1u, 0, 0, 1 }; blit.dstOffsets[1] = { (int32_t)sScW, (int32_t)sScH, 1 };
				sFn.CmdBlitImage(cmd, sVirtImgs[vi], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, sRealImgs[realIdx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, 0u);
			}

			VkImageMemoryBarrier post[2] = {};
			post[0] = pre[0];
			post[0].srcAccessMask = 0x00000800u; post[0].dstAccessMask = 0;
			post[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; post[0].newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
			post[1] = pre[1];
			post[1].srcAccessMask = 0x00001000u; post[1].dstAccessMask = 0;
			post[1].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; post[1].newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
			sFn.CmdPipelineBarrier(cmd, 0x00001000u, 0x00002000u, 0, 0, nullptr, 0, nullptr, 2, post);
			sFn.EndCommandBuffer(cmd);

			VkSemaphore allWaits[17];
			VkFlags allStages[17];
			for (uint32_t i = 0; i < clampedWait; ++i) { allWaits[i] = pi->pWaitSemaphores[i]; allStages[i] = 0x00010000u; }
			allWaits[clampedWait] = sPassAvailSem[slot];
			allStages[clampedWait] = 0x00001000u;

			VkSemaphore sigSems[2] = { sPassDoneSem[slot], sPassFenceSem[slot] };
			VkSubmitInfo si = { 4u, nullptr, clampedWait + 1u, allWaits, allStages, 1u, &cmd, dxvkFence ? 2u : 1u, sigSems };
			VkPresentInfoKHR realPi = { 1000001001u, nullptr, 1u, &sPassDoneSem[slot], 1u, &sRealSc, &realIdx, nullptr };

			EnterCriticalSection(&sQueueLock);
			VkResult sr = sOrigQueueSubmit(q, 1, &si, sPassFence[slot]);
			if (sr == VK_SUCCESS && dxvkFence) {
				const VkFlags fws = 0x00002000u;
				VkSubmitInfo fsi = { 4u, nullptr, 1u, &sPassFenceSem[slot], &fws, 0, nullptr, 0, nullptr };
				sOrigQueueSubmit(q, 1, &fsi, dxvkFence);
			}
			VkResult pr = (sr == VK_SUCCESS) ? sOrigQueuePresent(q, &realPi) : sr;
			if (sr == VK_SUCCESS && pr < 0) {
				if (sFn.WaitForFences(sIcdDev, 1, &sPassFence[slot], VK_TRUE, 100ull * 1000 * 1000) == VK_SUCCESS) {
					RecreateSemaphore(sIcdDev, sPassDoneSem[slot]);
				}
			}
			LeaveCriticalSection(&sQueueLock);
			LeaveCriticalSection(&sSwapLock);

			if (pi->pResults) pi->pResults[0] = pr;
			return pr;
		}

		inline void* __stdcall HookedIcdGdpa(VkDevice dev, const char* name) {
			void* fn = sOrigIcdGdpa(dev, name);
			if (!fn || !name) return fn;
			if (!sIcdDev) sIcdDev = dev;
			if (strcmp(name, "vkGetDeviceQueue") == 0)        { sOrigGetDevQueue  = (PfnGetDevQueue)fn;  return (void*)&HookedGetDevQueue; }
			if (strcmp(name, "vkGetDeviceQueue2") == 0)       { sOrigGetDevQueue2 = (PfnGetDevQueue2)fn; return (void*)&HookedGetDevQueue2; }
			if (strcmp(name, "vkQueueSubmit") == 0)           { sOrigQueueSubmit  = (PfnQueueSubmit)fn;  return (void*)&HookedQueueSubmit; }
			if (strcmp(name, "vkQueueSubmit2") == 0 ||
				strcmp(name, "vkQueueSubmit2KHR") == 0)       { sOrigQueueSubmit2 = (PfnQueueSubmit2)fn; return (void*)&HookedQueueSubmit2; }
			if (strcmp(name, "vkQueueWaitIdle") == 0)         { sOrigQueueWaitIdle = (PfnQueueWaitIdle)fn; return (void*)&HookedQueueWaitIdle; }
			if (strcmp(name, "vkCreateSwapchainKHR") == 0)    { sOrigCreateSc     = (PfnCreateSc)fn;     return (void*)&ProxyCreateSwapchainKHR; }
			if (strcmp(name, "vkDestroySwapchainKHR") == 0)   { sOrigDestroySc    = (PfnDestroySc)fn;    return (void*)&ProxyDestroySwapchainKHR; }
			if (strcmp(name, "vkGetSwapchainImagesKHR") == 0) { sOrigGetScImgs    = (PfnGetScImgs)fn;    return (void*)&ProxyGetSwapchainImagesKHR; }
			if (strcmp(name, "vkAcquireNextImageKHR") == 0)   { sOrigAcqNext      = (PfnAcqNext)fn;      return (void*)&ProxyAcquireNextImageKHR; }
			if (strcmp(name, "vkAcquireNextImage2KHR") == 0)  { sOrigAcqNext2     = (PfnAcqNext2)fn;     return (void*)&ProxyAcquireNextImage2KHR; }
			if (strcmp(name, "vkQueuePresentKHR") == 0)       { sOrigQueuePresent = (PfnQueuePresent)fn; return (void*)&ProxyQueuePresentKHR; }
			if (strcmp(name, "vkWaitForPresentKHR") == 0)     { sOrigWaitPresent  = (PfnWaitPresent)fn;  return (void*)&ProxyWaitForPresent; }
			if (strcmp(name, "vkWaitForPresent2KHR") == 0)    { sOrigWaitPresent2 = (PfnWaitPresent2)fn; return (void*)&ProxyWaitForPresent2; }
			return fn;
		}

		inline VkResult __stdcall HookedIcdCreateDevice(VkPhysicalDevice phys, const VkDeviceCreateInfo* ci, const void* alloc, VkDevice* outDev) {
			VkResult r = -1;
			bool triedExtraQ = false;
			uint32_t chosenFam = 0;
			uint32_t extraIdx = 0;

			// Reserve 1 dedicated hardware VkQueue on the graphics+present queue family so our FG pacer blits + presents
			// concurrently without ever waiting behind DXVK's heavy 3D scene queue!
			if (ci && ci->queueCreateInfoCount > 0 && ci->pQueueCreateInfos && sOrigIcdGipa && sIcdInst) {
				auto getQfp = reinterpret_cast<PfnGetPhysQfp>(sOrigIcdGipa(sIcdInst, "vkGetPhysicalDeviceQueueFamilyProperties"));
				uint32_t qfc = 0;
				VkQueueFamilyProperties qfps[16] = {};
				if (getQfp) {
					getQfp(phys, &qfc, nullptr);
					if (qfc > 16) qfc = 16;
					if (qfc > 0) getQfp(phys, &qfc, qfps);
				}
				std::vector<VkDeviceQueueCreateInfo> qcis(ci->pQueueCreateInfos, ci->pQueueCreateInfos + ci->queueCreateInfoCount);
				std::vector<float> extraPrios;
				for (auto& q : qcis) {
					const uint32_t fam = q.queueFamilyIndex;
					const bool isGfx = (fam < qfc) ? ((qfps[fam].queueFlags & 0x01u) != 0) : (fam == 0);
					const uint32_t maxCnt = (fam < qfc) ? qfps[fam].queueCount : 0u;
					if (isGfx && maxCnt > q.queueCount && q.pQueuePriorities) {
						chosenFam = fam;
						extraIdx = q.queueCount;
						extraPrios.assign(q.pQueuePriorities, q.pQueuePriorities + q.queueCount);
						extraPrios.push_back(1.0f);
						q.queueCount = (uint32_t)extraPrios.size();
						q.pQueuePriorities = extraPrios.data();
						triedExtraQ = true;
						break;
					}
				}
				if (triedExtraQ) {
					VkDeviceCreateInfo ciMod = *ci;
					ciMod.pQueueCreateInfos = qcis.data();
					r = sOrigCreateDevice(phys, &ciMod, alloc, outDev);
					if (r != VK_SUCCESS) {
						triedExtraQ = false;
						r = sOrigCreateDevice(phys, ci, alloc, outDev);
					}
				}
			}
			if (!triedExtraQ && r != VK_SUCCESS) {
				r = sOrigCreateDevice(phys, ci, alloc, outDev);
			}

			if (r == VK_SUCCESS && outDev && *outDev && !sIcdDev) {
				sIcdPhys = phys;
				sIcdDev = *outDev;
				if (triedExtraQ) {
					sQueueFam = chosenFam;
					sPresentQueueIdx = extraIdx;
					PfnIcdGdpa gdpa = sOrigIcdGdpa;
					if (!gdpa && sOrigIcdGipa && sIcdInst) gdpa = reinterpret_cast<PfnIcdGdpa>(sOrigIcdGipa(sIcdInst, "vkGetDeviceProcAddr"));
					if (gdpa) {
						auto getQ = reinterpret_cast<PfnGetDevQueue>(gdpa(sIcdDev, "vkGetDeviceQueue"));
						if (getQ) {
							getQ(sIcdDev, sQueueFam, sPresentQueueIdx, &sPresentQueue);
							sHasDedicatedPresQ = (sPresentQueue != nullptr);
							if (sHasDedicatedPresQ) {
								Logger::Log("UNOFFICIAL VkSwapProxy: reserved dedicated hardware present VkQueue (fam=%u idx=%u) — zero DXVK 3D queue blocking!",
									sQueueFam, sPresentQueueIdx);
							}
						}
					}
				} else if (ci && ci->queueCreateInfoCount > 0 && ci->pQueueCreateInfos) {
					sQueueFam = ci->pQueueCreateInfos[0].queueFamilyIndex;
				}
				EnsureMemProps();
			}
			return r;
		}

		inline void* __stdcall HookedIcdGipa(VkInstance inst, const char* name) {
			if (inst && !sIcdInst) sIcdInst = inst;
			void* fn = sOrigIcdGipa(inst, name);
			if (!fn || !name) return fn;
			if (strcmp(name, "vkGetDeviceProcAddr") == 0) {
				sOrigIcdGdpa = (PfnIcdGdpa)fn;
				return (void*)&HookedIcdGdpa;
			}
			if (strcmp(name, "vkCreateDevice") == 0) {
				sOrigCreateDevice = (PfnCreateDevice)fn;
				return (void*)&HookedIcdCreateDevice;
			}
			return fn;
		}

		inline std::string FindNvidia32IcdPath() {
			HKEY root = nullptr;
			const char* baseKey = "SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}";
			if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, baseKey, 0, KEY_READ | KEY_WOW64_64KEY, &root) != ERROR_SUCCESS) return "";
			std::string result;
			for (DWORD idx = 0; idx < 32 && result.empty(); ++idx) {
				char subName[64] = {};
				DWORD subLen = sizeof(subName);
				if (RegEnumKeyExA(root, idx, subName, &subLen, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
				HKEY sub = nullptr;
				if (RegOpenKeyExA(root, subName, 0, KEY_READ | KEY_WOW64_64KEY, &sub) != ERROR_SUCCESS) continue;
				char buf[2048] = {};
				DWORD bufLen = sizeof(buf) - 2, type = 0;
				if (RegQueryValueExA(sub, "OpenGLDriverNameWoW", nullptr, &type, reinterpret_cast<LPBYTE>(buf), &bufLen) == ERROR_SUCCESS) {
					const char* p = buf;
					while (*p) {
						if (strstr(p, "nvoglv32.dll") || strstr(p, "NVOGLV32.DLL")) {
							result = p;
							break;
						}
						if (type != REG_MULTI_SZ) break;
						p += strlen(p) + 1;
					}
				}
				RegCloseKey(sub);
			}
			RegCloseKey(root);
			return result;
		}
	} // namespace detail

	inline void InstallIcdHook() {
		detail::EnsureLocks();
		if (detail::sInstalled) return;
		const std::string nvPath = detail::FindNvidia32IcdPath();
		if (nvPath.empty()) return;
		HMODULE nv = GetModuleHandleA("nvoglv32.dll");
		if (!nv) nv = LoadLibraryA(nvPath.c_str());
		if (!nv) return;
		detail::sOrigIcdGipa = reinterpret_cast<detail::PfnIcdGipa>(GetProcAddress(nv, "vk_icdGetInstanceProcAddr"));
		if (!detail::sOrigIcdGipa) return;
		DetourTransactionBegin();
		DetourUpdateThread(GetCurrentThread());
		DetourAttach(reinterpret_cast<PVOID*>(&detail::sOrigIcdGipa), reinterpret_cast<PVOID>(&detail::HookedIcdGipa));
		if (DetourTransactionCommit() == NO_ERROR) {
			detail::sInstalled = true;
			Logger::Log("UNOFFICIAL VkSwapProxy: hooked NVIDIA 32-bit ICD (%s) below ReShade/RTSS/Steam for single-swapchain G-SYNC FG.", nvPath.c_str());
		}
	}

	inline void SetPreferredPresentMode(uint32_t pm) {
		detail::sPreferredPm = (pm <= 2u) ? pm : 2u;
	}

	inline bool IsActive() {
		return detail::sInstalled && InterlockedCompareExchange(&detail::sSwapActive, 0, 0) != 0;
	}

	inline bool AttachHelper(NvrDlssShared* shared, ID3D9NvrExtSharedFence* outputFence) {
		detail::EnsureLocks();
		if (!detail::sInstalled || !shared || !outputFence || shared->fgVkReady == 0) return false;
		if (!detail::sIcdDev || !detail::EnsureDevFns(detail::sIcdDev)) return false;
		detail::EnsureMemProps();
		if (!detail::sHasMemProps) return false;

		EnterCriticalSection(&detail::sHelperLock);
		if (detail::sShared == shared && InterlockedCompareExchange(&detail::sBundlesReady, 0, 0) != 0) {
			LeaveCriticalSection(&detail::sHelperLock);
			return true;
		}
		if (detail::sAttachFailedShared == shared) {
			LeaveCriticalSection(&detail::sHelperLock);
			return false;
		}
		if (detail::sPacerThread) {
			InterlockedExchange(&detail::sStopPacer, 1);
			const DWORD wr = WaitForSingleObject(detail::sPacerThread, 4000);
			CloseHandle(detail::sPacerThread);
			detail::sPacerThread = nullptr;
			if (wr != WAIT_OBJECT_0) {
				Logger::Log("UNOFFICIAL VkSwapProxy: previous pacer thread did not exit in 4s; refusing re-attach.");
				LeaveCriticalSection(&detail::sHelperLock);
				return false;
			}
		}
		detail::ReleaseBundleImages();
		if (detail::sOutputFence) { detail::sOutputFence->Release(); detail::sOutputFence = nullptr; }

		detail::sShared = shared;
		detail::sOutputFence = outputFence;
		detail::sOutputFence->AddRef();

		// P7-09: Import only the active frames per bundle slot (2 for 2x/FSR31, up to 4 for 4x MFG).
		const uint32_t bundleFrames = (shared->fgBundleFrameCount >= 2u && shared->fgBundleFrameCount <= NVR_DLSS_FG_MAX_BUNDLE_FRAMES)
			? shared->fgBundleFrameCount
			: NVR_DLSS_FG_MAX_BUNDLE_FRAMES;
		bool ok = true;
		for (uint32_t b = 0; b < NVR_DLSS_FG_BUNDLE_SLOTS && ok; ++b) {
			for (uint32_t f = 0; f < bundleFrames && ok; ++f) {
				ok = detail::ImportBundleImage(shared->fgVkBundleImgs[b][f], detail::sBundleImgs[b][f]);
			}
		}
		if (!ok) {
			// Close any remaining unvisited NT handles so none leak in FalloutNV.exe.
			for (uint32_t b = 0; b < NVR_DLSS_FG_BUNDLE_SLOTS; ++b) {
				for (uint32_t f = 0; f < NVR_DLSS_FG_MAX_BUNDLE_FRAMES; ++f) {
					const LONG64 rem = InterlockedExchange64(reinterpret_cast<volatile LONG64*>(&shared->fgVkBundleImgs[b][f].handle), 0);
					if (rem) CloseHandle((HANDLE)(uintptr_t)(uint64_t)rem);
				}
			}
			Logger::Log("UNOFFICIAL VkSwapProxy: failed to import %ux%u bundle images into DXVK VkDevice.", NVR_DLSS_FG_BUNDLE_SLOTS, bundleFrames);
			detail::ReleaseBundleImages();
			if (detail::sOutputFence) { detail::sOutputFence->Release(); detail::sOutputFence = nullptr; }
			detail::sShared = nullptr;
			detail::sAttachFailedShared = shared;
			LeaveCriticalSection(&detail::sHelperLock);
			return false;
		}

		shared->fgVkPresenterActive = 1u;
		InterlockedExchange(&detail::sBundlesReady, 1);
		InterlockedExchange(&detail::sStopPacer, 0);
		detail::sPacerThread = CreateThread(nullptr, 0, detail::PacerThreadProc, nullptr, 0, nullptr);
		LeaveCriticalSection(&detail::sHelperLock);
		Logger::Log("UNOFFICIAL VkSwapProxy: attached 5x4 zero-copy VRAM bundle ring (%ux%u) -> native single-swapchain G-SYNC pacer active!",
			detail::sBundleImgs[0][0].width, detail::sBundleImgs[0][0].height);
		return detail::sPacerThread != nullptr;
	}

	inline void DetachHelper() {
		if (!detail::sLocksInit) return;
		EnterCriticalSection(&detail::sHelperLock);
		detail::sAttachFailedShared = nullptr;
		bool pacerStopped = true;
		if (detail::sPacerThread) {
			InterlockedExchange(&detail::sStopPacer, 1);
			const DWORD wr = WaitForSingleObject(detail::sPacerThread, 4000);
			CloseHandle(detail::sPacerThread);
			detail::sPacerThread = nullptr;
			pacerStopped = (wr == WAIT_OBJECT_0);
		}
		if (pacerStopped) {
			if (detail::sShared) {
				detail::sShared->fgVkPresenterActive = 0u;
				detail::sShared->fgVkActiveSlot = -1;
			}
			detail::ReleaseBundleImages();
			if (detail::sOutputFence) { detail::sOutputFence->Release(); detail::sOutputFence = nullptr; }
			detail::sShared = nullptr;
		} else {
			InterlockedExchange(&detail::sBundlesReady, 0);
			Logger::Log("UNOFFICIAL VkSwapProxy: pacer thread did not exit within 4s during DetachHelper; keeping bundle references alive to prevent UAF.");
		}
		LeaveCriticalSection(&detail::sHelperLock);
	}

} // namespace NvrVkSwapProxy
