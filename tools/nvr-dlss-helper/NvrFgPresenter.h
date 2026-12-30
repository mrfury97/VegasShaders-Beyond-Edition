#pragma once
// UNOFFICIAL 2026-12-26 protocol 7 (v5): Independent 64-bit DXGI 1.5 DirectComposition / True G-SYNC Independent-Flip Presenter
// inside NvrDlssHelper.exe with zero-copy Vulkan -> D3D11 NT-handle interop, non-layered HWND Allow-Tearing G-SYNC (pm=2),
// MaxFrameLatency=3 (pm=2) / 2 (pm=0/1), lossless-free FIFO ring selection, and outlier-safe PLL pacing (Pacing = 0 / 1 / 2).

#include <mmsystem.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <dxgi1_5.h>
#include <dcomp.h>
#include <shobjidl.h>

namespace NvrFgPresenter {

	constexpr uint32_t kBundleSlots = 5;
	constexpr uint32_t kMaxBundleFrames = NVR_DLSS_FG_MAX_OUTPUTS + 1; // interp[0..2] + real

	struct SharedBundleImage {
		ID3D11Texture2D*          d3dTex = nullptr;
		ID3D11ShaderResourceView* d3dSrv = nullptr;
		VkImage                   image  = VK_NULL_HANDLE;
		VkDeviceMemory            memory = VK_NULL_HANDLE;
		uint32_t                  width  = 0;
		uint32_t                  height = 0;
		VkFormat                  format = VK_FORMAT_B8G8R8A8_UNORM;
	};

	struct Bundle {
		SharedBundleImage frames[kMaxBundleFrames];
		uint64_t          gpuDoneValue = 0; // outputReady timeline value marking this bundle GPU-ready
		uint32_t          frameCount   = 0; // total frames in bundle (interpCount + 1, or 1 on reset)
		int64_t           arrivalQpc   = 0;
		uint64_t          seq          = 0;
		ID3D11Query*      d3dDoneQuery = nullptr; // D3D11_QUERY_EVENT tracking GPU read completion on DXGI overlay path
		volatile LONG     d3dInFlight  = 0;       // 1 while D3D11/DXGI flip queue may still be reading this bundle's textures
	};

	struct State {
		VkInstance       instance    = VK_NULL_HANDLE;
		VkPhysicalDevice physical    = VK_NULL_HANDLE;
		VkDevice         device      = VK_NULL_HANDLE;
		uint32_t         queueFamily = 0;
		VkQueue          queue       = VK_NULL_HANDLE;
		CRITICAL_SECTION* queueLock  = nullptr;
		VkSemaphore      outputReady = VK_NULL_HANDLE;
		VkPhysicalDeviceMemoryProperties memProps = {};
		uint8_t          deviceLuid[8] = {};
		bool             hasLuid     = false;
		NvrDlssShared*   shared      = nullptr;
		LARGE_INTEGER    qpcFreq     = {};
		void (*logFn)(const char*, ...) = nullptr;

		// D3D11 / DXGI objects on the exact same GPU LUID as Vulkan
		IDXGIFactory5*          dxgiFactory  = nullptr;
		IDXGIAdapter1*          dxgiAdapter  = nullptr;
		ID3D11Device*           d3dDev       = nullptr;
		ID3D11DeviceContext*    d3dCtx       = nullptr;
		ID3D11VertexShader*     blitVs       = nullptr;
		ID3D11PixelShader*      blitPs       = nullptr;
		ID3D11SamplerState*     pointSamp    = nullptr;
		ID3D11RasterizerState*  cullNoneRs   = nullptr;
		bool                    blitTried    = false;
		BOOL                    allowTearing = FALSE;

		Bundle           bundles[kBundleSlots];
		uint32_t         width        = 0;
		uint32_t         height       = 0;
		uint32_t         activeBundleFrames = kMaxBundleFrames;
		bool             imagesReady  = false;

		CRITICAL_SECTION handoffLock  = {};
		uint64_t         publishedSeq = 0;
		uint64_t         consumedSeq  = 0;
		uint32_t         writeCursor  = 0;
		volatile LONG    activeSlot   = -1; // slot currently being scanned out by presenter (never overwritten!)
		int64_t          lastPubQpc   = 0;
		double           pubEmaRealMs = 16.67;
		HANDLE           wakeEvent    = nullptr;
		HANDLE           thread       = nullptr;
		volatile LONG    stopFlag     = 0;
	};

	inline int32_t FindMemType(const VkPhysicalDeviceMemoryProperties& mp, uint32_t bits, VkMemoryPropertyFlags flags) {
		for (uint32_t i = 0; i < mp.memoryTypeCount; ++i)
			if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & flags) == flags) return (int32_t)i;
		for (uint32_t i = 0; i < mp.memoryTypeCount; ++i)
			if (bits & (1u << i)) return (int32_t)i;
		return -1;
	}

	inline int64_t NowQpc() {
		LARGE_INTEGER t = {};
		QueryPerformanceCounter(&t);
		return t.QuadPart;
	}

	inline double QpcToMs(const State& s, int64_t delta) {
		return s.qpcFreq.QuadPart ? ((double)delta * 1000.0 / (double)s.qpcFreq.QuadPart) : 0.0;
	}

	inline int64_t MsToQpc(const State& s, double ms) {
		return s.qpcFreq.QuadPart ? (int64_t)(ms * (double)s.qpcFreq.QuadPart / 1000.0) : 0;
	}

	inline void ImgBarrier(VkCommandBuffer cmd, VkImage img, VkAccessFlags srcA, VkAccessFlags dstA,
		VkImageLayout oldL, VkImageLayout newL, VkPipelineStageFlags srcS, VkPipelineStageFlags dstS) {
		VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
		b.srcAccessMask = srcA;
		b.dstAccessMask = dstA;
		b.oldLayout = oldL;
		b.newLayout = newL;
		b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.image = img;
		b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
		vkCmdPipelineBarrier(cmd, srcS, dstS, 0, 0, nullptr, 0, nullptr, 1, &b);
	}

	inline bool CreateD3D11DeviceMatchingLuid(State& s) {
		if (s.d3dDev) return true;
		if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&s.dxgiFactory))) || !s.dxgiFactory) {
			if (s.logFn) s.logFn("FG Presenter: CreateDXGIFactory1 failed");
			return false;
		}
		s.dxgiFactory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &s.allowTearing, sizeof(s.allowTearing));

		IDXGIAdapter1* best = nullptr;
		for (UINT i = 0; ; ++i) {
			IDXGIAdapter1* cand = nullptr;
			if (s.dxgiFactory->EnumAdapters1(i, &cand) == DXGI_ERROR_NOT_FOUND) break;
			DXGI_ADAPTER_DESC1 desc = {};
			cand->GetDesc1(&desc);
			if (s.hasLuid && memcmp(&desc.AdapterLuid, s.deviceLuid, 8) == 0) {
				if (best) best->Release();
				best = cand;
				break;
			}
			if (!best && desc.VendorId == 0x10DE) {
				best = cand;
			} else {
				cand->Release();
			}
		}
		if (!best) {
			if (s.logFn) s.logFn("FG Presenter: no matching NVIDIA DXGI adapter found");
			return false;
		}
		s.dxgiAdapter = best;

		const D3D_FEATURE_LEVEL fls[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
		HRESULT hr = D3D11CreateDevice(s.dxgiAdapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
			D3D11_CREATE_DEVICE_BGRA_SUPPORT, fls, 2, D3D11_SDK_VERSION,
			&s.d3dDev, nullptr, &s.d3dCtx);
		if (FAILED(hr) || !s.d3dDev || !s.d3dCtx) {
			if (s.logFn) s.logFn("FG Presenter: D3D11CreateDevice failed (0x%08lX)", (unsigned long)hr);
			return false;
		}
		return true;
	}

	inline bool CreateSharedD3D11VkTexture(State& s, uint32_t w, uint32_t h, SharedBundleImage& out,
		HANDLE parentProc = nullptr, NvrDlssImageDesc* outDesc = nullptr) {
		auto getHandleProps = (PFN_vkGetMemoryWin32HandlePropertiesKHR)vkGetDeviceProcAddr(
			s.device, "vkGetMemoryWin32HandlePropertiesKHR");

		// Keep NO D3D11_BIND_UNORDERED_ACCESS / NO VK_IMAGE_USAGE_STORAGE_BIT so NVIDIA hardware DCC compression
		// stays 100% enabled on the 5x4 shared bundle ring (avoids ~0.55ms helper + ~0.25ms copy bandwidth penalty!).
		D3D11_TEXTURE2D_DESC td = {};
		td.Width = w;
		td.Height = h;
		td.MipLevels = 1;
		td.ArraySize = 1;
		td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		td.SampleDesc.Count = 1;
		td.Usage = D3D11_USAGE_DEFAULT;
		td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
		td.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED;

		HRESULT hr = s.d3dDev->CreateTexture2D(&td, nullptr, &out.d3dTex);
		if (FAILED(hr) || !out.d3dTex) {
			if (s.logFn) s.logFn("FG Presenter: CreateTexture2D(%ux%u) failed (0x%08lX)", w, h, (unsigned long)hr);
			return false;
		}
		s.d3dDev->CreateShaderResourceView(out.d3dTex, nullptr, &out.d3dSrv);

		IDXGIResource1* res1 = nullptr;
		hr = out.d3dTex->QueryInterface(IID_PPV_ARGS(&res1));
		if (FAILED(hr) || !res1) return false;
		HANDLE ntHandle = nullptr;
		hr = res1->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &ntHandle);
		res1->Release();
		if (FAILED(hr) || !ntHandle) {
			if (s.logFn) s.logFn("FG Presenter: CreateSharedHandle failed (0x%08lX)", (unsigned long)hr);
			return false;
		}

		VkExternalMemoryImageCreateInfo emi = { VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO };
		emi.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;

		VkImageCreateInfo ici = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &emi };
		ici.imageType = VK_IMAGE_TYPE_2D;
		ici.format = VK_FORMAT_B8G8R8A8_UNORM;
		ici.extent = { w, h, 1 };
		ici.mipLevels = 1;
		ici.arrayLayers = 1;
		ici.samples = VK_SAMPLE_COUNT_1_BIT;
		ici.tiling = VK_IMAGE_TILING_OPTIMAL;
		ici.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
			VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
		ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
		ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

		VkResult vr = vkCreateImage(s.device, &ici, nullptr, &out.image);
		if (vr != VK_SUCCESS) {
			CloseHandle(ntHandle);
			if (s.logFn) s.logFn("FG Presenter: vkCreateImage (D3D11 interop) failed (%d)", (int)vr);
			return false;
		}

		VkMemoryRequirements mr = {};
		vkGetImageMemoryRequirements(s.device, out.image, &mr);
		uint32_t validBits = mr.memoryTypeBits;
		if (getHandleProps) {
			VkMemoryWin32HandlePropertiesKHR hp = { VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR };
			if (getHandleProps(s.device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, ntHandle, &hp) == VK_SUCCESS) {
				validBits &= hp.memoryTypeBits;
			}
		}
		int32_t mt = FindMemType(s.memProps, validBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
		if (mt < 0) {
			CloseHandle(ntHandle);
			if (s.logFn) s.logFn("FG Presenter: no compatible memory type for D3D11 shared texture (bits=0x%X)", validBits);
			return false;
		}

		VkMemoryDedicatedAllocateInfo ded = { VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO };
		ded.image = out.image;
		VkImportMemoryWin32HandleInfoKHR imp = { VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR, &ded };
		imp.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
		imp.handle = ntHandle;

		VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &imp };
		mai.allocationSize = mr.size;
		mai.memoryTypeIndex = (uint32_t)mt;
		vr = vkAllocateMemory(s.device, &mai, nullptr, &out.memory);
		if (vr == VK_SUCCESS && parentProc && outDesc) {
			HANDLE remoteH = nullptr;
			if (DuplicateHandle(GetCurrentProcess(), ntHandle, parentProc, &remoteH, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
				memset(outDesc, 0, sizeof(*outDesc));
				outDesc->handle = (uint64_t)(uintptr_t)remoteH;
				outDesc->allocationSize = mr.size;
				outDesc->memoryTypeIndex = (uint32_t)mt;
				outDesc->vkFormat = (uint32_t)VK_FORMAT_B8G8R8A8_UNORM;
				outDesc->width = w;
				outDesc->height = h;
				outDesc->usage = ici.usage;
				outDesc->tiling = (uint32_t)VK_IMAGE_TILING_OPTIMAL;
				outDesc->layout = (uint32_t)VK_IMAGE_LAYOUT_GENERAL;
				outDesc->handleType = (uint32_t)VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
				outDesc->dedicated = 1u;
			}
		}
		CloseHandle(ntHandle);
		if (vr != VK_SUCCESS) {
			if (s.logFn) s.logFn("FG Presenter: vkAllocateMemory (D3D11 import) failed (%d)", (int)vr);
			return false;
		}
		vr = vkBindImageMemory(s.device, out.image, out.memory, 0);
		if (vr != VK_SUCCESS) {
			if (s.logFn) s.logFn("FG Presenter: vkBindImageMemory failed (%d)", (int)vr);
			return false;
		}
		out.width = w;
		out.height = h;
		out.format = VK_FORMAT_B8G8R8A8_UNORM;
		return true;
	}

	inline bool EnsureBlitPipeline(State& s) {
		if (s.blitVs && s.blitPs && s.pointSamp && s.cullNoneRs) return true;
		if (s.blitTried || !s.d3dDev) return false;
		s.blitTried = true;

		HMODULE compMod = LoadLibraryW(L"d3dcompiler_47.dll");
		auto pCompile = compMod ? (pD3DCompile)GetProcAddress(compMod, "D3DCompile") : nullptr;
		if (!pCompile) {
			if (s.logFn) s.logFn("FG Presenter: d3dcompiler_47.dll unavailable; using CopyResource");
			return false;
		}

		static const char* const kVsSrc =
			"struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };"
			"VSOut main(uint id : SV_VertexID) {"
			"  VSOut o;"
			"  o.uv = float2((id << 1) & 2, id & 2);"
			"  o.pos = float4(o.uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);"
			"  return o;"
			"}";
		static const char* const kPsSrc =
			"Texture2D srcTex : register(t0);"
			"SamplerState smp : register(s0);"
			"float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {"
			"  return float4(srcTex.SampleLevel(smp, uv, 0.0).rgb, 1.0);"
			"}";

		ID3DBlob* vsBlob = nullptr;
		ID3DBlob* psBlob = nullptr;
		HRESULT hrV = pCompile(kVsSrc, strlen(kVsSrc), nullptr, nullptr, nullptr, "main", "vs_5_0", 0, 0, &vsBlob, nullptr);
		HRESULT hrP = pCompile(kPsSrc, strlen(kPsSrc), nullptr, nullptr, nullptr, "main", "ps_5_0", 0, 0, &psBlob, nullptr);
		if (FAILED(hrV) || !vsBlob || FAILED(hrP) || !psBlob) {
			if (vsBlob) vsBlob->Release();
			if (psBlob) psBlob->Release();
			if (s.logFn) s.logFn("FG Presenter: 3D blit shader compile failed (vs=0x%08lX ps=0x%08lX)", (unsigned long)hrV, (unsigned long)hrP);
			return false;
		}

		HRESULT hr1 = s.d3dDev->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &s.blitVs);
		HRESULT hr2 = s.d3dDev->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &s.blitPs);
		vsBlob->Release();
		psBlob->Release();

		D3D11_SAMPLER_DESC sd = {};
		sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
		sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		sd.MaxLOD = D3D11_FLOAT32_MAX;
		HRESULT hr3 = s.d3dDev->CreateSamplerState(&sd, &s.pointSamp);

		D3D11_RASTERIZER_DESC rd = {};
		rd.FillMode = D3D11_FILL_SOLID;
		rd.CullMode = D3D11_CULL_NONE;
		rd.DepthClipEnable = TRUE;
		HRESULT hr4 = s.d3dDev->CreateRasterizerState(&rd, &s.cullNoneRs);

		if (FAILED(hr1) || FAILED(hr2) || FAILED(hr3) || FAILED(hr4)) {
			if (s.blitVs)     { s.blitVs->Release();     s.blitVs     = nullptr; }
			if (s.blitPs)     { s.blitPs->Release();     s.blitPs     = nullptr; }
			if (s.pointSamp)  { s.pointSamp->Release();  s.pointSamp  = nullptr; }
			if (s.cullNoneRs) { s.cullNoneRs->Release(); s.cullNoneRs = nullptr; }
			return false;
		}
		if (s.logFn) s.logFn("FG Presenter: D3D11 3D blit pipeline ready (R8G8B8A8 RTV Draw for NVIDIA G-SYNC detection)");
		return true;
	}

	inline bool SelfTestInterop(State& s, VkCommandBuffer cmd) {
		if (!CreateD3D11DeviceMatchingLuid(s)) return false;
		EnsureBlitPipeline(s);
		SharedBundleImage testImg;
		if (!CreateSharedD3D11VkTexture(s, 64, 64, testImg)) return false;

		vkResetCommandBuffer(cmd, 0);
		VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
		bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		vkBeginCommandBuffer(cmd, &bi);
		ImgBarrier(cmd, testImg.image, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
			VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
			VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
		VkClearColorValue cc = {};
		cc.float32[0] = 64.0f / 255.0f;
		cc.float32[1] = 128.0f / 255.0f;
		cc.float32[2] = 192.0f / 255.0f;
		cc.float32[3] = 1.0f;
		VkImageSubresourceRange sr = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
		vkCmdClearColorImage(cmd, testImg.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cc, 1, &sr);
		ImgBarrier(cmd, testImg.image, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT,
			VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
			VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
		vkEndCommandBuffer(cmd);
		VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
		si.commandBufferCount = 1; si.pCommandBuffers = &cmd;
		vkQueueSubmit(s.queue, 1, &si, VK_NULL_HANDLE);
		vkQueueWaitIdle(s.queue);

		D3D11_TEXTURE2D_DESC sd = {};
		sd.Width = 64; sd.Height = 64; sd.MipLevels = 1; sd.ArraySize = 1;
		sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM; sd.SampleDesc.Count = 1;
		sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		ID3D11Texture2D* stg = nullptr;
		bool ok = false;
		uint32_t px = 0;
		if (SUCCEEDED(s.d3dDev->CreateTexture2D(&sd, nullptr, &stg)) && stg) {
			s.d3dCtx->CopyResource(stg, testImg.d3dTex);
			D3D11_MAPPED_SUBRESOURCE map = {};
			if (SUCCEEDED(s.d3dCtx->Map(stg, 0, D3D11_MAP_READ, 0, &map))) {
				px = *reinterpret_cast<const uint32_t*>(map.pData);
				s.d3dCtx->Unmap(stg, 0);
				ok = (px == 0xFF4080C0u);
			}
			stg->Release();
		}
		if (s.logFn) s.logFn("FG Presenter interop self-test: Vulkan->D3D11 DCC BGRA8 zero-copy %s (pixel=0x%08X, expected 0xFF4080C0)", ok ? "PASSED" : "FAILED", px);
		if (testImg.image) vkDestroyImage(s.device, testImg.image, nullptr);
		if (testImg.memory) vkFreeMemory(s.device, testImg.memory, nullptr);
		if (testImg.d3dSrv) testImg.d3dSrv->Release();
		if (testImg.d3dTex) testImg.d3dTex->Release();
		if (s.cullNoneRs) { s.cullNoneRs->Release(); s.cullNoneRs = nullptr; }
		if (s.pointSamp)  { s.pointSamp->Release();  s.pointSamp  = nullptr; }
		if (s.blitPs)     { s.blitPs->Release();     s.blitPs     = nullptr; }
		if (s.blitVs)     { s.blitVs->Release();     s.blitVs     = nullptr; }
		return ok;
	}

	inline bool CreateBundleImages(State& s, uint32_t w, uint32_t h, VkCommandBuffer initCmd, uint32_t maxFramesPerBundle = kMaxBundleFrames) {
		if (!w || !h) return false;
		if (!CreateD3D11DeviceMatchingLuid(s)) return false;
		s.width = w;
		s.height = h;
		// P7-09: Allocate only activeFramesPerBundle = min(max(fgMultiFrameMax, 1), NVR_DLSS_FG_MAX_OUTPUTS) + 1
		// (2 for 2x / FSR 3.1.4 instead of 4, saving 10 full-res shared textures).
		const uint32_t activeFrames = std::min(std::max(maxFramesPerBundle, 2u), kMaxBundleFrames);
		s.activeBundleFrames = activeFrames;
		if (s.shared) s.shared->fgBundleFrameCount = activeFrames;

		const bool wantExportToParent = (s.shared && s.shared->parentPid && s.shared->fgVkPresenterActive != 0u);
		HANDLE parentProc = wantExportToParent
			? OpenProcess(PROCESS_DUP_HANDLE, FALSE, s.shared->parentPid) : nullptr;
		bool allExported = (parentProc != nullptr);

		for (uint32_t b = 0; b < kBundleSlots; ++b) {
			for (uint32_t f = 0; f < activeFrames; ++f) {
				NvrDlssImageDesc* descPtr = parentProc ? &s.shared->fgVkBundleImgs[b][f] : nullptr;
				if (!CreateSharedD3D11VkTexture(s, w, h, s.bundles[b].frames[f], parentProc, descPtr)) {
					if (parentProc) CloseHandle(parentProc);
					return false;
				}
				if (descPtr && descPtr->handle == 0) allExported = false;
			}
			if (!s.bundles[b].d3dDoneQuery) {
				D3D11_QUERY_DESC qd = {};
				qd.Query = D3D11_QUERY_EVENT;
				s.d3dDev->CreateQuery(&qd, &s.bundles[b].d3dDoneQuery);
			}
			InterlockedExchange(&s.bundles[b].d3dInFlight, 0);
		}
		if (s.shared) s.shared->fgConsumedSeqLo = 0;

		// Protocol 8: mark shared bundle images ready for 32-bit FalloutNV.exe's in-process Vulkan G-SYNC presenter
		// (synchronizes directly on the existing cross-process outputReady timeline semaphore — zero extra semaphore import!).
		if (parentProc && allExported) {
			s.shared->fgVkBundleSem = 0;
			s.shared->fgVkActiveSlot = -1;
			s.shared->fgVkEmaRealUs = 16670u;
			MemoryBarrier();
			s.shared->fgVkReady = 1u;
			if (s.logFn) s.logFn("FG Presenter: exported %ux%u D3D11/Vk DCC BGRA8 bundle textures to FalloutNV.exe (Protocol 8 Vulkan G-SYNC ready)", kBundleSlots, activeFrames);
		} else if (s.logFn) {
			s.logFn("FG Presenter: could not export %ux%u bundle textures to parentPid=%u (openProc=%d allExported=%d)",
				kBundleSlots, activeFrames, s.shared ? s.shared->parentPid : 0u, parentProc ? 1 : 0, allExported ? 1 : 0);
		}
		if (parentProc) CloseHandle(parentProc);

		vkResetCommandBuffer(initCmd, 0);
		VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
		bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		if (vkBeginCommandBuffer(initCmd, &bi) != VK_SUCCESS) return false;
		for (uint32_t b = 0; b < kBundleSlots; ++b) {
			for (uint32_t f = 0; f < activeFrames; ++f) {
				ImgBarrier(initCmd, s.bundles[b].frames[f].image, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
					VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
					VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
			}
		}
		if (vkEndCommandBuffer(initCmd) != VK_SUCCESS) return false;
		VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
		si.commandBufferCount = 1;
		si.pCommandBuffers = &initCmd;
		if (s.queueLock) EnterCriticalSection(s.queueLock);
		VkResult sr = vkQueueSubmit(s.queue, 1, &si, VK_NULL_HANDLE);
		vkQueueWaitIdle(s.queue);
		if (s.queueLock) LeaveCriticalSection(s.queueLock);
		if (sr != VK_SUCCESS) return false;
		s.imagesReady = true;
		return true;
	}

	// Reserve the oldest non-active bundle slot BEFORE RecordFg so DLSS-G can write generated frames directly into it!
	inline uint32_t ReserveBundleSlot(State& s) {
		uint32_t slot = 0;
		EnterCriticalSection(&s.handoffLock);
		const LONG active = InterlockedCompareExchange(&s.activeSlot, -1, -1);
		LONG excludeVk = s.shared ? (LONG)s.shared->fgVkActiveSlot : -1;
		for (int attempt = 0; attempt < 2; ++attempt) {
			uint64_t bestSeq = UINT64_MAX;
			bool found = false;
			slot = 0;
			for (uint32_t i = 0; i < kBundleSlots; ++i) {
				if ((LONG)i == active || (LONG)i == excludeVk) continue;
				if (InterlockedCompareExchange(&s.bundles[i].d3dInFlight, 0, 0) != 0) continue;
				const uint64_t sq = s.bundles[i].seq;
				if (sq < bestSeq) {
					bestSeq = sq;
					slot = i;
					found = true;
				}
			}
			if (!found) {
				for (uint32_t i = 0; i < kBundleSlots; ++i) {
					if ((LONG)i == active || (LONG)i == excludeVk) continue;
					const uint64_t sq = s.bundles[i].seq;
					if (sq < bestSeq) {
						bestSeq = sq;
						slot = i;
					}
				}
			}
			s.bundles[slot].seq = 0;
			s.bundles[slot].frameCount = 0;
			if (s.shared) {
				s.shared->fgVkSlots[slot].seq = 0;
				s.shared->fgVkSlots[slot].frameCount = 0;
				MemoryBarrier();
				// Dekker check: if 32-bit PacerThreadProc claimed this slot right before our seq=0 store,
				// leave seq=0 (pacer already latched curSlot/curCount locally) and pick the next oldest slot.
				const LONG vkNow = (LONG)s.shared->fgVkActiveSlot;
				if (vkNow == (LONG)slot && attempt == 0) {
					excludeVk = vkNow;
					continue;
				}
			}
			break;
		}
		LeaveCriticalSection(&s.handoffLock);
		s.writeCursor++;
		return slot;
	}

	// Copy ONLY the single real frame into a pre-reserved bundle slot via pure DMA vkCmdCopyImage (ZERO 3D/ROP blit!).
	inline void RecordBundleRealCopy(State& s, VkCommandBuffer cmd, uint32_t slot, uint32_t frameIdx,
		VkImage realImg, uint32_t srcW, uint32_t srcH, bool sameFormat) {
		VkImage dst = s.bundles[slot].frames[frameIdx].image;
		VkImageMemoryBarrier pre[2] = {};
		pre[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		pre[0].srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
		pre[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
		pre[0].oldLayout = VK_IMAGE_LAYOUT_GENERAL; pre[0].newLayout = VK_IMAGE_LAYOUT_GENERAL;
		pre[0].srcQueueFamilyIndex = pre[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		pre[0].image = realImg; pre[0].subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

		pre[1].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		pre[1].srcAccessMask = VK_ACCESS_MEMORY_READ_BIT;
		pre[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		pre[1].oldLayout = VK_IMAGE_LAYOUT_GENERAL; pre[1].newLayout = VK_IMAGE_LAYOUT_GENERAL;
		pre[1].srcQueueFamilyIndex = pre[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		pre[1].image = dst; pre[1].subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 2, pre);

		if (sameFormat && srcW == s.width && srcH == s.height) {
			VkImageCopy cp = {};
			cp.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
			cp.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
			cp.extent = { s.width, s.height, 1 };
			vkCmdCopyImage(cmd, realImg, VK_IMAGE_LAYOUT_GENERAL, dst, VK_IMAGE_LAYOUT_GENERAL, 1, &cp);
		} else {
			VkImageBlit region = {};
			region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
			region.srcOffsets[1] = { (int32_t)srcW, (int32_t)srcH, 1 };
			region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
			region.dstOffsets[1] = { (int32_t)s.width, (int32_t)s.height, 1 };
			vkCmdBlitImage(cmd, realImg, VK_IMAGE_LAYOUT_GENERAL, dst, VK_IMAGE_LAYOUT_GENERAL, 1, &region, VK_FILTER_NEAREST);
		}

		VkImageMemoryBarrier post = pre[1];
		post.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		post.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &post);
	}

	inline uint32_t RecordBundleCopy(State& s, VkCommandBuffer cmd,
		const VkImage* interpImgs, uint32_t interpCount, VkImage realImg,
		uint32_t srcW, uint32_t srcH, bool isReset) {
		const uint32_t slot = ReserveBundleSlot(s);
		Bundle& bd = s.bundles[slot];

		// Batch all pre-copy barriers, issue all 2..4 4K blits concurrently, then 1 post-barrier (eliminates 6-9 serial full-pipeline flushes!).
		VkImage srcs[kMaxBundleFrames] = {};
		VkImage dsts[kMaxBundleFrames] = {};
		uint32_t copyCnt = 0;
		if (isReset || interpCount == 0) {
			srcs[copyCnt] = realImg; dsts[copyCnt] = bd.frames[0].image; copyCnt++;
		} else {
			const uint32_t maxInterp = (s.activeBundleFrames > 1u) ? (s.activeBundleFrames - 1u) : 1u;
			if (interpCount > maxInterp) interpCount = maxInterp;
			for (uint32_t i = 0; i < interpCount; ++i) {
				srcs[copyCnt] = interpImgs[i]; dsts[copyCnt] = bd.frames[i].image; copyCnt++;
			}
			srcs[copyCnt] = realImg; dsts[copyCnt] = bd.frames[interpCount].image; copyCnt++;
		}

		VkImageMemoryBarrier pre[kMaxBundleFrames * 2] = {};
		uint32_t preCnt = 0;
		for (uint32_t i = 0; i < copyCnt; ++i) {
			VkImageMemoryBarrier& bs = pre[preCnt++];
			bs.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
			bs.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
			bs.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
			bs.oldLayout = VK_IMAGE_LAYOUT_GENERAL; bs.newLayout = VK_IMAGE_LAYOUT_GENERAL;
			bs.srcQueueFamilyIndex = bs.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			bs.image = srcs[i]; bs.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

			VkImageMemoryBarrier& bdBar = pre[preCnt++];
			bdBar.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
			bdBar.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT;
			bdBar.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
			bdBar.oldLayout = VK_IMAGE_LAYOUT_GENERAL; bdBar.newLayout = VK_IMAGE_LAYOUT_GENERAL;
			bdBar.srcQueueFamilyIndex = bdBar.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			bdBar.image = dsts[i]; bdBar.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
		}
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, preCnt, pre);

		VkImageBlit region = {};
		region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
		region.srcOffsets[1] = { (int32_t)srcW, (int32_t)srcH, 1 };
		region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
		region.dstOffsets[1] = { (int32_t)s.width, (int32_t)s.height, 1 };
		for (uint32_t i = 0; i < copyCnt; ++i) {
			vkCmdBlitImage(cmd, srcs[i], VK_IMAGE_LAYOUT_GENERAL, dsts[i], VK_IMAGE_LAYOUT_GENERAL, 1, &region, VK_FILTER_NEAREST);
		}

		VkImageMemoryBarrier post[kMaxBundleFrames] = {};
		for (uint32_t i = 0; i < copyCnt; ++i) {
			post[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
			post[i].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
			post[i].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
			post[i].oldLayout = VK_IMAGE_LAYOUT_GENERAL; post[i].newLayout = VK_IMAGE_LAYOUT_GENERAL;
			post[i].srcQueueFamilyIndex = post[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			post[i].image = dsts[i]; post[i].subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
		}
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, copyCnt, post);
		return slot;
	}

	inline void PublishBundle(State& s, uint32_t slot, uint64_t gpuDoneValue, uint32_t frameCount) {
		const int64_t now = NowQpc();
		EnterCriticalSection(&s.handoffLock);
		if (s.lastPubQpc > 0 && now > s.lastPubQpc) {
			const double rawDtMs = QpcToMs(s, now - s.lastPubQpc);
			// Ignore huge pause gaps (>120ms) and clamp transient cell-load spikes to 35ms so a single
			// 55ms hitch does not drag emaRealMs upward and make the next 15 bundles run sluggishly slow.
			if (rawDtMs >= 3.0 && rawDtMs <= 120.0) {
				const double dtMs = std::min(rawDtMs, 35.0);
				s.pubEmaRealMs = s.pubEmaRealMs * 0.85 + dtMs * 0.15;
			}
		}
		s.lastPubQpc = now;
		const uint64_t nextSeq = s.publishedSeq + 1;
		s.bundles[slot].gpuDoneValue = gpuDoneValue;
		s.bundles[slot].frameCount = frameCount;
		s.bundles[slot].arrivalQpc = now;
		s.bundles[slot].seq = nextSeq;
		s.publishedSeq = nextSeq;
		if (s.shared) {
			s.shared->fgVkEmaRealUs = (uint32_t)(s.pubEmaRealMs * 1000.0);
			s.shared->fgVkSlots[slot].gpuDoneValue = gpuDoneValue;
			s.shared->fgVkSlots[slot].frameCount = frameCount;
			s.shared->fgVkSlots[slot].disabled = s.shared->fgLastDisabled;
			s.shared->fgVkSlots[slot].arrivalQpc = now;
			MemoryBarrier();
			s.shared->fgVkSlots[slot].seq = nextSeq;
		}
		LeaveCriticalSection(&s.handoffLock);
		if (s.wakeEvent) SetEvent(s.wakeEvent);
	}

	struct DxgiCtx {
		HWND                    hwnd          = nullptr;
		bool                    externalHwnd  = false;
		bool                    useDcomp      = true;
		bool                    use3dBlit     = false;
		uint32_t                width         = 0;
		uint32_t                height        = 0;
		uint32_t                reqMode       = 0xFFFFFFFFu;
		IDXGISwapChain1*        swapchain     = nullptr;
		ID3D11Texture2D*        backBuffer    = nullptr;
		ID3D11RenderTargetView* backBufferRtv = nullptr;
		HANDLE                  frameWaitObj  = nullptr;
		IDCompositionDevice*    dcompDev      = nullptr;
		IDCompositionTarget*    dcompTgt      = nullptr;
		IDCompositionVisual*    dcompVis      = nullptr;
		ITaskbarList*           taskbar       = nullptr;
	};

	inline void DestroyDxgiSwapchain(DxgiCtx& dc, bool destroyWindow) {
		if (dc.frameWaitObj)  { CloseHandle(dc.frameWaitObj);  dc.frameWaitObj  = nullptr; }
		if (dc.backBufferRtv) { dc.backBufferRtv->Release();   dc.backBufferRtv = nullptr; }
		if (dc.backBuffer)    { dc.backBuffer->Release();      dc.backBuffer    = nullptr; }
		if (dc.dcompVis)      { dc.dcompVis->Release();        dc.dcompVis      = nullptr; }
		if (dc.dcompTgt)      { dc.dcompTgt->Release();        dc.dcompTgt      = nullptr; }
		if (dc.dcompDev)      { dc.dcompDev->Release();        dc.dcompDev      = nullptr; }
		if (dc.swapchain)     { dc.swapchain->Release();       dc.swapchain     = nullptr; }
		dc.width = dc.height = 0;
		dc.use3dBlit = false;
		if (destroyWindow && dc.hwnd) {
			if (dc.externalHwnd) {
				if (IsWindow(dc.hwnd)) ShowWindowAsync(dc.hwnd, SW_HIDE);
			} else {
				DestroyWindow(dc.hwnd);
			}
			dc.hwnd = nullptr;
			dc.externalHwnd = false;
		}
	}

	inline LRESULT CALLBACK OverlayWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
		if (msg == WM_ERASEBKGND) return 1;
		if (msg == WM_SETCURSOR) { SetCursor(nullptr); return TRUE; }
		if (msg == WM_NCHITTEST) return HTTRANSPARENT;
		if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
		return DefWindowProcW(hwnd, msg, wp, lp);
	}

	inline bool EnsureDxgiSwapchain(State& s, DxgiCtx& dc, int x, int y, uint32_t w, uint32_t h, uint32_t reqMode, HWND hostHwnd) {
		if (!w || !h) return false;
		const bool wantDcomp = (reqMode != 2u); // pm 0 = DComp PLL, pm 1 = DComp VSync + PLL, pm 2 = HWND G-SYNC/VRR Allow-Tearing + PLL
		const bool wantExternal = !wantDcomp && hostHwnd && IsWindow(hostHwnd);
		const bool hwndMismatch = (dc.externalHwnd != wantExternal) || (wantExternal && dc.hwnd != hostHwnd);
		if (dc.swapchain && dc.hwnd && IsWindow(dc.hwnd) && !hwndMismatch && dc.width == w && dc.height == h && dc.reqMode == reqMode && dc.useDcomp == wantDcomp) {
			return true;
		}

		const bool needNewWnd = !dc.hwnd || !IsWindow(dc.hwnd) || (dc.useDcomp != wantDcomp) || hwndMismatch;
		DestroyDxgiSwapchain(dc, needNewWnd);

		if (!dc.hwnd) {
			if (wantExternal) {
				// Use FalloutNV.exe's foreground-PID HWND directly so PID(swapchain HWND) == PID(GetForegroundWindow())!
				dc.hwnd = hostHwnd;
				dc.externalHwnd = true;
			} else {
				HINSTANCE inst = GetModuleHandleW(nullptr);
				DWORD ex = wantDcomp
					? (WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP)
					: (WS_EX_TOPMOST | WS_EX_NOACTIVATE);
				DWORD st = wantDcomp ? WS_POPUP : (WS_POPUP | WS_CLIPSIBLINGS);
				dc.hwnd = CreateWindowExW(ex, L"NvrDlssFgOverlayWnd", wantDcomp ? L"VegasShaders DLSS-G Presenter" : L"",
					st, x, y, (int)w, (int)h, nullptr, nullptr, inst, nullptr);
				dc.externalHwnd = false;
				if (!dc.hwnd) {
					if (s.logFn) s.logFn("FG Presenter: CreateWindowExW failed (Win32 error %lu)", GetLastError());
					return false;
				}
			}
		}

		const bool want3dBlit = !wantDcomp && EnsureBlitPipeline(s);
		DXGI_SWAP_CHAIN_DESC1 sd = {};
		sd.Width = w;
		sd.Height = h;
		sd.Format = want3dBlit ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM;
		sd.SampleDesc.Count = 1;
		sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
		sd.BufferCount = wantDcomp ? 4 : 3;
		// CreateSwapChainForComposition requires DXGI_SCALING_STRETCH (DXGI_SCALING_NONE fails with DXGI_ERROR_INVALID_CALL 0x887A0001).
		sd.Scaling = DXGI_SCALING_STRETCH;
		sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
		sd.AlphaMode = wantDcomp ? DXGI_ALPHA_MODE_IGNORE : DXGI_ALPHA_MODE_UNSPECIFIED;
		// Verified via gsync_probe Mode 1 (BLUE): pm=2 uses ONLY DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING (no waitable object flag),
		// BufferCount=3, R8G8B8A8_UNORM, DXGI_SCALING_STRETCH, and 3D RTV Draw(3, 0) for instant Hardware Independent Flip + G-SYNC.
		sd.Flags = wantDcomp ? DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT : 0u;

		HRESULT hr = E_FAIL;
		if (wantDcomp) {
			hr = s.dxgiFactory->CreateSwapChainForComposition(s.d3dDev, &sd, nullptr, &dc.swapchain);
			if (FAILED(hr) || !dc.swapchain) {
				if (s.logFn) s.logFn("FG Presenter: CreateSwapChainForComposition(%ux%u) failed (0x%08lX)", w, h, (unsigned long)hr);
				return false;
			}
			IDXGIDevice* dxgiDev = nullptr;
			if (FAILED(s.d3dDev->QueryInterface(IID_PPV_ARGS(&dxgiDev))) || !dxgiDev) { DestroyDxgiSwapchain(dc, false); return false; }
			hr = DCompositionCreateDevice(dxgiDev, IID_PPV_ARGS(&dc.dcompDev));
			dxgiDev->Release();
			if (FAILED(hr) || !dc.dcompDev) {
				if (s.logFn) s.logFn("FG Presenter: DCompositionCreateDevice failed (0x%08lX)", (unsigned long)hr);
				DestroyDxgiSwapchain(dc, false);
				return false;
			}
			if (FAILED(dc.dcompDev->CreateTargetForHwnd(dc.hwnd, TRUE, &dc.dcompTgt)) ||
				FAILED(dc.dcompDev->CreateVisual(&dc.dcompVis)) ||
				FAILED(dc.dcompVis->SetContent(dc.swapchain)) ||
				FAILED(dc.dcompTgt->SetRoot(dc.dcompVis)) ||
				FAILED(dc.dcompDev->Commit())) {
				if (s.logFn) s.logFn("FG Presenter: DirectComposition visual binding failed");
				DestroyDxgiSwapchain(dc, false);
				return false;
			}
		} else {
			if (s.allowTearing) sd.Flags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
			hr = s.dxgiFactory->CreateSwapChainForHwnd(s.d3dDev, dc.hwnd, &sd, nullptr, nullptr, &dc.swapchain);
			if (FAILED(hr) || !dc.swapchain) {
				if (s.logFn) s.logFn("FG Presenter: CreateSwapChainForHwnd(%ux%u) failed (0x%08lX)", w, h, (unsigned long)hr);
				return false;
			}
			s.dxgiFactory->MakeWindowAssociation(dc.hwnd, DXGI_MWA_NO_ALT_ENTER);
		}

		// Match Lossless Scaling's Max frame latency = 3 on G-SYNC/Allow-Tearing (pm=2); use 2 on DComp (pm=0/1).
		const UINT maxLat = wantDcomp ? 2u : 3u;
		if (wantDcomp) {
			IDXGISwapChain2* sc2 = nullptr;
			if (SUCCEEDED(dc.swapchain->QueryInterface(IID_PPV_ARGS(&sc2))) && sc2) {
				sc2->SetMaximumFrameLatency(maxLat);
				dc.frameWaitObj = sc2->GetFrameLatencyWaitableObject();
				sc2->Release();
			}
		} else {
			IDXGIDevice1* dev1 = nullptr;
			if (SUCCEEDED(s.d3dDev->QueryInterface(IID_PPV_ARGS(&dev1))) && dev1) {
				dev1->SetMaximumFrameLatency(maxLat);
				dev1->Release();
			}
		}

		hr = dc.swapchain->GetBuffer(0, IID_PPV_ARGS(&dc.backBuffer));
		if (FAILED(hr) || !dc.backBuffer) {
			DestroyDxgiSwapchain(dc, false);
			return false;
		}
		if (want3dBlit) {
			if (FAILED(s.d3dDev->CreateRenderTargetView(dc.backBuffer, nullptr, &dc.backBufferRtv)) || !dc.backBufferRtv) {
				DestroyDxgiSwapchain(dc, false);
				return false;
			}
		}
		dc.width = w;
		dc.height = h;
		dc.reqMode = reqMode;
		dc.useDcomp = wantDcomp;
		dc.use3dBlit = want3dBlit;
		if (s.logFn) {
			s.logFn("FG Presenter: DXGI 1.5 %s swapchain ready (%ux%u, %s, %u buffers, maxLat=%u, pm=%u, tear=%d, blit3d=%d, waitable=%d, host=%s)",
				wantDcomp ? "DirectComposition" : "Flip-Model HWND (G-SYNC)", w, h,
				want3dBlit ? "R8G8B8A8" : "B8G8R8A8", sd.BufferCount, maxLat, reqMode,
				(int)s.allowTearing, want3dBlit ? 1 : 0, dc.frameWaitObj ? 1 : 0,
				dc.externalHwnd ? "game-pid" : "helper-pid");
		}
		return true;
	}

	inline double WaitFrameLatency(const State& s, const DxgiCtx& dc) {
		if (!dc.frameWaitObj) return 0.0;
		const int64_t t0 = NowQpc();
		WaitForSingleObject(dc.frameWaitObj, 100);
		return QpcToMs(s, NowQpc() - t0);
	}

	inline bool PresentImage(State& s, DxgiCtx& dc, const SharedBundleImage& srcImg, ID3D11Query* doneQuery, double& outCopyMs, double& outPresMs) {
		if (!dc.swapchain || !dc.backBuffer || !srcImg.d3dTex) return false;
		const int64_t t0 = NowQpc();
		if (dc.use3dBlit && dc.backBufferRtv && srcImg.d3dSrv && s.blitVs && s.blitPs) {
			// Fullscreen 3D Draw(3, 0) into R8G8B8A8 swapchain RTV so NVIDIA's D3D11 driver classifies
			// this swapchain as a real 3D renderer and engages G-SYNC / Hardware Independent Flip.
			D3D11_VIEWPORT vp = { 0.0f, 0.0f, (float)dc.width, (float)dc.height, 0.0f, 1.0f };
			s.d3dCtx->RSSetViewports(1, &vp);
			s.d3dCtx->RSSetState(s.cullNoneRs);
			s.d3dCtx->OMSetRenderTargets(1, &dc.backBufferRtv, nullptr);
			s.d3dCtx->IASetInputLayout(nullptr);
			s.d3dCtx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			s.d3dCtx->VSSetShader(s.blitVs, nullptr, 0);
			s.d3dCtx->PSSetShader(s.blitPs, nullptr, 0);
			s.d3dCtx->PSSetSamplers(0, 1, &s.pointSamp);
			s.d3dCtx->PSSetShaderResources(0, 1, &srcImg.d3dSrv);
			s.d3dCtx->Draw(3, 0);
			ID3D11ShaderResourceView* nullSrv = nullptr;
			ID3D11RenderTargetView* nullRtv = nullptr;
			s.d3dCtx->PSSetShaderResources(0, 1, &nullSrv);
			s.d3dCtx->OMSetRenderTargets(1, &nullRtv, nullptr);
		} else if (srcImg.width == dc.width && srcImg.height == dc.height) {
			s.d3dCtx->CopyResource(dc.backBuffer, srcImg.d3dTex);
		} else {
			D3D11_BOX box = { 0, 0, 0, std::min(srcImg.width, dc.width), std::min(srcImg.height, dc.height), 1 };
			s.d3dCtx->CopySubresourceRegion(dc.backBuffer, 0, 0, 0, 0, srcImg.d3dTex, 0, &box);
		}
		// Mark GPU completion of the D3D11 draw/copy reading srcImg.d3dTex BEFORE Present flushes the command buffer.
		if (doneQuery) s.d3dCtx->End(doneQuery);
		const int64_t t1 = NowQpc();

		UINT syncInt = (dc.reqMode == 1u) ? 1u : 0u;
		UINT flags = (!dc.useDcomp && syncInt == 0u && s.allowTearing) ? DXGI_PRESENT_ALLOW_TEARING : 0u;
		HRESULT hr = dc.swapchain->Present(syncInt, flags);
		const int64_t t2 = NowQpc();
		outCopyMs = QpcToMs(s, t1 - t0);
		outPresMs = QpcToMs(s, t2 - t1);
		return SUCCEEDED(hr);
	}

	inline DWORD WINAPI ThreadProc(LPVOID param) {
		State& s = *static_cast<State*>(param);
		timeBeginPeriod(1);
		// HIGHEST (not TIME_CRITICAL) so spin-wait never starves NvrDlssHelper's DLSS SR/FG worker thread.
		SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);

		HINSTANCE inst = GetModuleHandleW(nullptr);
		const wchar_t* const kCls = L"NvrDlssFgOverlayWnd";
		WNDCLASSEXW wc = { sizeof(wc) };
		wc.style = CS_HREDRAW | CS_VREDRAW;
		wc.lpfnWndProc = OverlayWndProc;
		wc.hInstance = inst;
		wc.lpszClassName = kCls;
		RegisterClassExW(&wc);

		const HRESULT coHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
		DxgiCtx dc;
		if (SUCCEEDED(CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dc.taskbar))) && dc.taskbar) {
			dc.taskbar->HrInit();
		}
		bool visible = false;
		bool cursorClipped = false;
		int curX = -99999, curY = -99999, curW = 0, curH = 0;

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
		double   sumSemWaitMs = 0.0, sumWaitObjMs = 0.0, sumCopyMs = 0.0, sumPresMs = 0.0, sumQBehind = 0.0;
		uint32_t semWaitCnt = 0, presCnt = 0, bundleCnt = 0, skippedBundles = 0, disabledBundles = 0;

		auto pumpMsgs = [&]() {
			if (!dc.hwnd || dc.externalHwnd) return;
			MSG msg;
			while (PeekMessageW(&msg, dc.hwnd, 0, 0, PM_REMOVE)) {
				TranslateMessage(&msg);
				DispatchMessageW(&msg);
			}
		};

		auto pollD3dCompletions = [&]() {
			if (!s.d3dCtx) return;
			for (uint32_t i = 0; i < kBundleSlots; ++i) {
				if (InterlockedCompareExchange(&s.bundles[i].d3dInFlight, 0, 0) != 0 && s.bundles[i].d3dDoneQuery) {
					BOOL done = FALSE;
					if (s.d3dCtx->GetData(s.bundles[i].d3dDoneQuery, &done, sizeof(done), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK && done) {
						InterlockedExchange(&s.bundles[i].d3dInFlight, 0);
					}
				}
			}
		};

		auto hideOverlay = [&]() {
			if (cursorClipped) {
				ClipCursor(nullptr);
				cursorClipped = false;
			}
			if (visible && dc.hwnd) {
				if (dc.externalHwnd) {
					if (IsWindow(dc.hwnd)) ShowWindowAsync(dc.hwnd, SW_HIDE);
				} else {
					ShowWindow(dc.hwnd, SW_HIDE);
				}
				visible = false;
				if (s.shared) s.shared->fgOverlayReady = 0;
			}
			bool anyInFlight = false;
			for (uint32_t i = 0; i < kBundleSlots; ++i) {
				if (InterlockedCompareExchange(&s.bundles[i].d3dInFlight, 0, 0) != 0) { anyInFlight = true; break; }
			}
			if (anyInFlight && s.d3dCtx) {
				s.d3dCtx->Flush();
				const int64_t flushStart = NowQpc();
				while (QpcToMs(s, NowQpc() - flushStart) < 50.0) {
					pollD3dCompletions();
					bool any = false;
					for (uint32_t i = 0; i < kBundleSlots; ++i) {
						if (InterlockedCompareExchange(&s.bundles[i].d3dInFlight, 0, 0) != 0) { any = true; break; }
					}
					if (!any) break;
					Sleep(1);
				}
			}
			for (uint32_t i = 0; i < kBundleSlots; ++i) InterlockedExchange(&s.bundles[i].d3dInFlight, 0);
			InterlockedExchange(&s.activeSlot, -1);
			nextFlipQpc = 0;
			lastPresentQpc = 0;
			curFrameIdx = curCount;
			primedReserve = false;
		};

		while (!InterlockedCompareExchange(&s.stopFlag, 0, 0)) {
			pumpMsgs();
			pollD3dCompletions();
			if (!s.shared || s.shared->quit) break;

			const bool wantShow = (s.shared->fgOverlayActive != 0) && (s.shared->fgOverlayMode != 0);
			HWND target = (HWND)(uintptr_t)s.shared->fgTargetHwnd;
			HWND fgWin = GetForegroundWindow();
			DWORD fgPid = 0;
			if (fgWin) GetWindowThreadProcessId(fgWin, &fgPid);
			const bool focused = target && IsWindow(target) && !IsIconic(target) && (fgPid == s.shared->parentPid);

			if (!wantShow || !focused) {
				hideOverlay();
				WaitForSingleObject(s.wakeEvent, 12);
				continue;
			}

			RECT cr = {};
			POINT pt = { 0, 0 };
			if (!GetClientRect(target, &cr) || !ClientToScreen(target, &pt)) {
				hideOverlay();
				Sleep(8);
				continue;
			}
			const int cw = cr.right - cr.left;
			const int ch = cr.bottom - cr.top;
			if (cw < 64 || ch < 64) {
				hideOverlay();
				Sleep(8);
				continue;
			}

			const uint32_t packed = s.shared->fgPresentMode;
			const uint32_t reqPm = packed & 0xFFu;
			const uint32_t pacing = std::min((packed >> 8) & 0xFFu, 2u);
			// Protocol 8: when FalloutNV.exe's single-swapchain Vulkan ICD G-SYNC proxy owns presentation, step aside cleanly.
			if (s.shared->fgVkPresenterActive != 0u) {
				hideOverlay();
				WaitForSingleObject(s.wakeEvent, 16);
				continue;
			}
			if (pacing != lastPacing) {
				lastPacing = pacing;
				primedReserve = false;
				starveRunMs = 0.0;
			}

			HWND hostHwnd = (HWND)(uintptr_t)s.shared->fgHostHwnd;
			const HWND prevHwnd = dc.hwnd;
			if (!EnsureDxgiSwapchain(s, dc, pt.x, pt.y, (uint32_t)cw, (uint32_t)ch, reqPm, hostHwnd)) {
				Sleep(16);
				continue;
			}
			if (dc.hwnd != prevHwnd) {
				visible = false;
				curX = -99999;
			}
			if (pt.x != curX || pt.y != curY || cw != curW || ch != curH) {
				UINT swpFlags = SWP_NOACTIVATE | SWP_NOSENDCHANGING | SWP_NOOWNERZORDER | (dc.externalHwnd ? SWP_ASYNCWINDOWPOS : 0u);
				SetWindowPos(dc.hwnd, HWND_TOPMOST, pt.x, pt.y, cw, ch, swpFlags);
				curX = pt.x; curY = pt.y; curW = cw; curH = ch;
			}

			uint64_t gpuCompleted = 0;
			vkGetSemaphoreCounterValue(s.device, s.outputReady, &gpuCompleted);

			double emaRealMs = 16.67;
			uint32_t readyCount = 0;
			uint64_t nextReadySeq = UINT64_MAX;
			uint32_t nextReadySlot = 0;
			uint32_t nextReadyFrames = 0;
			uint64_t newestReadySeq = 0;
			uint32_t newestReadySlot = 0;
			uint32_t newestReadyFrames = 0;
			uint64_t oldestPendingGpuVal = UINT64_MAX;

			EnterCriticalSection(&s.handoffLock);
			emaRealMs = s.pubEmaRealMs;
			for (uint32_t i = 0; i < kBundleSlots; ++i) {
				const Bundle& b = s.bundles[i];
				if (b.seq == 0 || b.seq <= curSeq || b.frameCount == 0) continue;
				if (b.gpuDoneValue <= gpuCompleted) {
					readyCount++;
					if (b.seq < nextReadySeq) {
						nextReadySeq = b.seq;
						nextReadySlot = i;
						nextReadyFrames = b.frameCount;
					}
					if (b.seq > newestReadySeq) {
						newestReadySeq = b.seq;
						newestReadySlot = i;
						newestReadyFrames = b.frameCount;
					}
				} else {
					if (b.gpuDoneValue < oldestPendingGpuVal) {
						oldestPendingGpuVal = b.gpuDoneValue;
					}
				}
			}
			LeaveCriticalSection(&s.handoffLock);

			// Pacing = 2 (Ultra-Smooth / Lossless Queue Target=1): prime 1 completed reserve bundle on cold start
			// or immediately after a long game-side hitch so Creation Engine's jitter NEVER starves scanout!
			if (pacing == 2u && !primedReserve && curFrameIdx >= curCount) {
				if (readyCount >= 2u) {
					primedReserve = true;
					starveRunMs = 0.0;
				} else if (readyCount == 1u && oldestPendingGpuVal != UINT64_MAX) {
					VkSemaphoreWaitInfo wi = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO };
					wi.semaphoreCount = 1; wi.pSemaphores = &s.outputReady; wi.pValues = &oldestPendingGpuVal;
					vkWaitSemaphores(s.device, &wi, 4ull * 1000 * 1000);
					continue;
				}
			}

			// NEVER teleport-skip bundles at readyCount == 2..3! Always consume in strict FIFO order and let the
			// smooth PLL compress stepMs to drain extra bundles with zero visual lurches. Only drop the oldest
			// unconsumed bundle on catastrophic ring saturation (readyCount >= 4, all non-active slots full).
			const bool catastrophic = (readyCount >= (kBundleSlots - 1u));
			const bool needNextBundle = (curFrameIdx >= curCount) || catastrophic;
			bool pickedNewBundle = false;
			if (needNextBundle) {
				if (readyCount == 0) {
					if (oldestPendingGpuVal != UINT64_MAX) {
						const int64_t sw0 = NowQpc();
						VkSemaphoreWaitInfo wi = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO };
						wi.semaphoreCount = 1;
						wi.pSemaphores = &s.outputReady;
						wi.pValues = &oldestPendingGpuVal;
						vkWaitSemaphores(s.device, &wi, 4ull * 1000 * 1000);
						const double wMs = QpcToMs(s, NowQpc() - sw0);
						sumSemWaitMs += wMs;
						semWaitCnt++;
						starveRunMs += wMs;
					} else {
						const int64_t sw0 = NowQpc();
						WaitForSingleObject(s.wakeEvent, 4);
						starveRunMs += QpcToMs(s, NowQpc() - sw0);
					}
					// If a real game hitch starved scanout for >= 12ms in Pacing=2, rebuild the 1-bundle reserve.
					if (pacing == 2u && starveRunMs >= 12.0) {
						primedReserve = false;
					}
					continue;
				}
				starveRunMs = 0.0;
				uint64_t pickSeq = nextReadySeq;
				uint32_t pickSlot = nextReadySlot;
				uint32_t pickFrames = nextReadyFrames;
				if (catastrophic) {
					// Ring completely full: jump to newest ready bundle and count every dropped seq accurately.
					pickSeq = newestReadySeq;
					pickSlot = newestReadySlot;
					pickFrames = newestReadyFrames;
				}
				if (curSeq > 0 && pickSeq > curSeq + 1) {
					skippedBundles += (uint32_t)(pickSeq - curSeq - 1);
				} else if (catastrophic && curFrameIdx < curCount) {
					skippedBundles++;
				}
				// Claim activeSlot under handoffLock and re-verify seq wasn't reclaimed by ReserveBundleSlot in between.
				bool slotStillValid = false;
				EnterCriticalSection(&s.handoffLock);
				if (s.bundles[pickSlot].seq == pickSeq && s.bundles[pickSlot].frameCount > 0) {
					InterlockedExchange(&s.activeSlot, (LONG)pickSlot);
					s.consumedSeq = pickSeq;
					slotStillValid = true;
				}
				LeaveCriticalSection(&s.handoffLock);
				if (!slotStillValid) continue;
				curSeq = pickSeq;
				curSlot = pickSlot;
				curCount = pickFrames;
				curFrameIdx = 0;
				InterlockedExchange(reinterpret_cast<volatile LONG*>(&s.shared->fgConsumedSeqLo), (LONG)(uint32_t)curSeq);
				bundleCnt++;
				if (s.shared->fgLastDisabled != 0) disabledBundles++;
				pickedNewBundle = true;
			}

			// Exact completed bundles waiting BEHIND the currently playing bundle (fixes Frame-0 off-by-one stutter!).
			const uint32_t queuedBehind = (readyCount > (pickedNewBundle ? 1u : 0u))
				? (readyCount - (pickedNewBundle ? 1u : 0u)) : 0u;
			sumQBehind += (double)queuedBehind;

			if (!visible) {
				UINT swpFlags = SWP_NOACTIVATE | SWP_NOSENDCHANGING | SWP_NOOWNERZORDER | SWP_SHOWWINDOW | (dc.externalHwnd ? SWP_ASYNCWINDOWPOS : 0u);
				SetWindowPos(dc.hwnd, HWND_TOPMOST, curX, curY, curW, curH, swpFlags);
				visible = true;
				s.shared->fgOverlayReady = 1;
			}
			// Keep cursor confined to the game monitor while FG overlay is actively showing in 3D gameplay.
			// Re-check GetClipCursor every frame because FNV / DirectInput / menus can clear ClipCursor(nullptr)
			// mid-session; hideOverlay() always releases ClipCursor(nullptr) on any menu/VS/ReShade/Alt-Tab.
			if (curW > 64 && curH > 64) {
				RECT wantClip = { curX, curY, curX + curW, curY + curH };
				RECT curClip = {};
				const bool needsReclip = !cursorClipped || !GetClipCursor(&curClip) ||
					curClip.left < wantClip.left || curClip.top < wantClip.top ||
					curClip.right > wantClip.right || curClip.bottom > wantClip.bottom;
				if (needsReclip && ClipCursor(&wantClip)) {
					cursorClipped = true;
				}
			}

			// Smooth monotonic Flip-Metering PLL driven by exact `queuedBehind`:
			//   - Pacing 0 (Low Latency, target 0):  0 -> 1.01x, 1 -> 0.91x, 2 -> 0.84x, >=3 -> 0.77x
			//   - Pacing 1 (Smooth, target 0..1):    0 -> 1.035x, 1 -> 0.96x, 2 -> 0.87x, >=3 -> 0.80x
			//   - Pacing 2 (Ultra-Smooth / Qt=1):    0 -> 1.065x, 1 -> 1.00x, 2 -> 0.91x, >=3 -> 0.82x
			double stepMs = std::clamp(emaRealMs / (double)std::max(curCount, 1u), 2.0, 33.3);
			if (pacing == 0u) {
				if (queuedBehind == 0u) stepMs *= 1.01;
				else if (queuedBehind == 1u) stepMs *= 0.91;
				else if (queuedBehind == 2u) stepMs *= 0.84;
				else stepMs *= 0.77;
			} else if (pacing == 1u) {
				if (queuedBehind == 0u) stepMs *= 1.035;
				else if (queuedBehind == 1u) stepMs *= 0.96;
				else if (queuedBehind == 2u) stepMs *= 0.87;
				else stepMs *= 0.80;
			} else {
				if (queuedBehind == 0u) stepMs *= 1.065;
				else if (queuedBehind == 1u) stepMs *= 1.00;
				else if (queuedBehind == 2u) stepMs *= 0.91;
				else stepMs *= 0.82;
			}

			// Wait on DXGI frame-latency object BEFORE QPC spin-wait so any DWM wait happens inside our sleep
			// window rather than pushing Present() past targetQpc!
			sumWaitObjMs += WaitFrameLatency(s, dc);

			const int64_t stepQpc = MsToQpc(s, stepMs);
			const int64_t now0 = NowQpc();
			if (nextFlipQpc == 0) {
				nextFlipQpc = now0;
			} else {
				// In fixed VSync mode (pm=1), submit ~1.2ms early so Present(1,0) snaps onto the target VBlank;
				// in G-SYNC Allow-Tearing (pm=2) and DComp Immediate (pm=0), present at exact nextFlipQpc!
				const int64_t targetQpc = (reqPm == 1u) ? (nextFlipQpc - MsToQpc(s, 1.2)) : nextFlipQpc;
				while (true) {
					const int64_t cur = NowQpc();
					if (cur >= targetQpc) break;
					const double remMs = QpcToMs(s, targetQpc - cur);
					if (remMs > 1.3) { Sleep(1); pollD3dCompletions(); }
					else YieldProcessor();
					if (InterlockedCompareExchange(&s.stopFlag, 0, 0) || s.shared->fgOverlayActive == 0) break;
				}
			}

			double copyMs = 0.0, presMs = 0.0;
			if (!PresentImage(s, dc, s.bundles[curSlot].frames[curFrameIdx], s.bundles[curSlot].d3dDoneQuery, copyMs, presMs)) {
				DestroyDxgiSwapchain(dc, false);
				continue;
			}
			if (s.bundles[curSlot].d3dDoneQuery) {
				InterlockedExchange(&s.bundles[curSlot].d3dInFlight, 1);
			}
			pollD3dCompletions();
			sumCopyMs += copyMs;
			sumPresMs += presMs;
			presCnt++;

			const int64_t flippedQpc = NowQpc();
			if (flippedQpc > nextFlipQpc + stepQpc) {
				nextFlipQpc = flippedQpc + stepQpc;
			} else {
				nextFlipQpc += stepQpc;
			}

			if (lastPresentQpc > 0) {
				const double dtUs = QpcToMs(s, flippedQpc - lastPresentQpc) * 1000.0;
				if (dtUs > 100.0 && dtUs < 100000.0) {
					scanUs[scanCount++ & 127u] = (uint32_t)dtUs;
					if ((scanCount & 31u) == 0) {
						const uint32_t n = std::min(scanCount, 128u);
						uint32_t sorted[128];
						uint64_t sum = 0;
						for (uint32_t i = 0; i < n; ++i) { sorted[i] = scanUs[i]; sum += scanUs[i]; }
						std::sort(sorted, sorted + n);
						const double avgUs = (double)sum / (double)n;
						const uint32_t fpsX10 = avgUs > 100.0 ? (uint32_t)(10000000.0 / avgUs + 0.5) : 0u;
						s.shared->fgPresentedFpsX10 = fpsX10;
						s.shared->fgPresentP99Us = sorted[(n * 99u) / 100u];
					}
				}
			}
			lastPresentQpc = flippedQpc;
			curFrameIdx++;

			if (s.logFn && presCnt >= 30 && QpcToMs(s, flippedQpc - lastLogQpc) >= 5000.0) {
				s.logFn("FG Presenter [%s %ux%u pm=%u pacing=%u]: scanout=%.1f FPS (p99 %.2f ms) | semWait=%.2fms waitObj=%.2fms copy=%.2fms pres=%.2fms | emaReal=%.2fms qAvg=%.2f bundles=%u skipped=%u dis=%u",
					dc.useDcomp ? "dcomp" : "hwnd-gsync", dc.width, dc.height, reqPm, pacing,
					(double)s.shared->fgPresentedFpsX10 / 10.0,
					(double)s.shared->fgPresentP99Us / 1000.0,
					semWaitCnt ? (sumSemWaitMs / semWaitCnt) : 0.0,
					presCnt ? (sumWaitObjMs / presCnt) : 0.0,
					presCnt ? (sumCopyMs / presCnt) : 0.0,
					presCnt ? (sumPresMs / presCnt) : 0.0,
					emaRealMs, presCnt ? (sumQBehind / presCnt) : 0.0,
					bundleCnt, skippedBundles, disabledBundles);
				lastLogQpc = flippedQpc;
				sumSemWaitMs = sumWaitObjMs = sumCopyMs = sumPresMs = sumQBehind = 0.0;
				semWaitCnt = presCnt = bundleCnt = skippedBundles = disabledBundles = 0;
			}
		}

		hideOverlay();
		DestroyDxgiSwapchain(dc, true);
		if (dc.taskbar) { dc.taskbar->Release(); dc.taskbar = nullptr; }
		if (SUCCEEDED(coHr)) CoUninitialize();
		timeEndPeriod(1);
		return 0;
	}

	inline bool Start(State& s) {
		if (!s.imagesReady || s.thread) return true;
		InitializeCriticalSection(&s.handoffLock);
		s.wakeEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		InterlockedExchange(&s.stopFlag, 0);
		s.thread = CreateThread(nullptr, 0, ThreadProc, &s, 0, nullptr);
		return s.thread != nullptr;
	}

	inline void Stop(State& s) {
		if (!s.thread) return;
		InterlockedExchange(&s.stopFlag, 1);
		if (s.wakeEvent) SetEvent(s.wakeEvent);
		const DWORD wr = WaitForSingleObject(s.thread, 4000);
		CloseHandle(s.thread);
		s.thread = nullptr;
		if (wr == WAIT_OBJECT_0) {
			for (uint32_t i = 0; i < kBundleSlots; ++i) {
				if (s.bundles[i].d3dDoneQuery) { s.bundles[i].d3dDoneQuery->Release(); s.bundles[i].d3dDoneQuery = nullptr; }
				InterlockedExchange(&s.bundles[i].d3dInFlight, 0);
			}
			if (s.wakeEvent) { CloseHandle(s.wakeEvent); s.wakeEvent = nullptr; }
			DeleteCriticalSection(&s.handoffLock);
		} else if (s.logFn) {
			s.logFn("FG Presenter: Stop wait timed out; keeping sync primitives alive until process exit.");
		}
	}

} // namespace NvrFgPresenter
