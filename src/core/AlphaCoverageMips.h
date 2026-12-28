#pragma once
// UNOFFICIAL 2026-12-13: Local Castano Alpha-Coverage-Preserving Mipmaps.
// Rebuilds mips 1..N alpha in-place on loaded DDS byte buffers (BC3/DXT5, BC2/DXT3, RGBA8/BGRA8,
// legacy DX9 or DX10 headers) using an up-to-8x8 local coverage grid and 14-step binary search,
// leaving RGB color blocks completely untouched (0.00 ms GPU cost, zero color degradation).
// Pure C++17 (no D3D9/Win32 headers) so VegasShaders.dll, NvrRtHelper.exe, and offline unit tests share it.

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace AlphaCoverageMips {

	struct RebuildResult {
		bool     rebuilt          = false;
		uint32_t width            = 0u;
		uint32_t height           = 0u;
		uint32_t mipsRebuilt      = 0u;
		uint8_t  cutoffU8         = 128u;
		float    mip0Coverage     = 0.0f;
		float    deepestBeforeCov = 0.0f;
		float    deepestAfterCov  = 0.0f;
	};

	enum class Format : uint8_t {
		Unsupported = 0,
		BC3,
		BC2,
		RGBA8,
	};

	namespace detail {

		inline uint32_t ReadU32(const uint8_t* p) {
			uint32_t v = 0u;
			std::memcpy(&v, p, 4u);
			return v;
		}

		inline size_t MipByteSize(Format fmt, uint32_t w, uint32_t h) {
			if (fmt == Format::RGBA8) return (size_t)w * (size_t)h * 4u;
			const size_t bx = ((size_t)w + 3u) / 4u;
			const size_t by = ((size_t)h + 3u) / 4u;
			return bx * by * 16u;
		}

		inline void DecodeBC3AlphaPlane(const uint8_t* src, uint32_t w, uint32_t h, std::vector<uint8_t>& out) {
			out.resize((size_t)w * (size_t)h);
			const uint32_t bxCount = (w + 3u) / 4u;
			const uint32_t byCount = (h + 3u) / 4u;
			for (uint32_t by = 0u; by < byCount; ++by) {
				for (uint32_t bx = 0u; bx < bxCount; ++bx) {
					const uint8_t* blk = src + ((size_t)by * bxCount + bx) * 16u;
					const uint8_t e0 = blk[0];
					const uint8_t e1 = blk[1];
					uint8_t pal[8];
					pal[0] = e0;
					pal[1] = e1;
					if (e0 > e1) {
						pal[2] = (uint8_t)((6u * e0 + 1u * e1 + 3u) / 7u);
						pal[3] = (uint8_t)((5u * e0 + 2u * e1 + 3u) / 7u);
						pal[4] = (uint8_t)((4u * e0 + 3u * e1 + 3u) / 7u);
						pal[5] = (uint8_t)((3u * e0 + 4u * e1 + 3u) / 7u);
						pal[6] = (uint8_t)((2u * e0 + 5u * e1 + 3u) / 7u);
						pal[7] = (uint8_t)((1u * e0 + 6u * e1 + 3u) / 7u);
					} else {
						pal[2] = (uint8_t)((4u * e0 + 1u * e1 + 2u) / 5u);
						pal[3] = (uint8_t)((3u * e0 + 2u * e1 + 2u) / 5u);
						pal[4] = (uint8_t)((2u * e0 + 3u * e1 + 2u) / 5u);
						pal[5] = (uint8_t)((1u * e0 + 4u * e1 + 2u) / 5u);
						pal[6] = 0u;
						pal[7] = 255u;
					}
					uint64_t bits = 0ull;
					for (int i = 0; i < 6; ++i)
						bits |= (uint64_t)blk[2 + i] << (8 * i);
					for (uint32_t py = 0u; py < 4u; ++py) {
						const uint32_t y = by * 4u + py;
						if (y >= h) break;
						uint8_t* row = out.data() + (size_t)y * w;
						for (uint32_t px = 0u; px < 4u; ++px) {
							const uint32_t x = bx * 4u + px;
							if (x >= w) break;
							const uint32_t idx = (uint32_t)((bits >> (3u * (py * 4u + px))) & 7ull);
							row[x] = pal[idx];
						}
					}
				}
			}
		}

		inline void EncodeBC3AlphaPlaneInPlace(uint8_t* dst, uint32_t w, uint32_t h, const uint8_t* alpha) {
			const uint32_t bxCount = (w + 3u) / 4u;
			const uint32_t byCount = (h + 3u) / 4u;
			for (uint32_t by = 0u; by < byCount; ++by) {
				for (uint32_t bx = 0u; bx < bxCount; ++bx) {
					uint8_t a[16];
					uint8_t aMin = 255u;
					uint8_t aMax = 0u;
					for (uint32_t py = 0u; py < 4u; ++py) {
						const uint32_t y = (std::min)(by * 4u + py, h - 1u);
						const uint8_t* row = alpha + (size_t)y * w;
						for (uint32_t px = 0u; px < 4u; ++px) {
							const uint32_t x = (std::min)(bx * 4u + px, w - 1u);
							const uint8_t v = row[x];
							a[py * 4u + px] = v;
							if (v < aMin) aMin = v;
							if (v > aMax) aMax = v;
						}
					}
					uint8_t* blk = dst + ((size_t)by * bxCount + bx) * 16u;
					blk[0] = aMax;
					blk[1] = aMin;
					uint64_t bits = 0ull;
					if (aMax > aMin) {
						int pal[8];
						pal[0] = aMax;
						pal[1] = aMin;
						for (int k = 0; k < 6; ++k)
							pal[2 + k] = ((6 - k) * (int)aMax + (k + 1) * (int)aMin + 3) / 7;
						for (int i = 0; i < 16; ++i) {
							int bestErr = 1000;
							uint64_t bestIdx = 0ull;
							for (int k = 0; k < 8; ++k) {
								const int d = std::abs((int)a[i] - pal[k]);
								if (d < bestErr) {
									bestErr = d;
									bestIdx = (uint64_t)k;
								}
							}
							bits |= bestIdx << (3 * i);
						}
					}
					for (int i = 0; i < 6; ++i)
						blk[2 + i] = (uint8_t)((bits >> (8 * i)) & 0xFFull);
					// Leave blk[8..15] (DXT1 RGB color block) untouched.
				}
			}
		}

		inline void DecodeBC2AlphaPlane(const uint8_t* src, uint32_t w, uint32_t h, std::vector<uint8_t>& out) {
			out.resize((size_t)w * (size_t)h);
			const uint32_t bxCount = (w + 3u) / 4u;
			const uint32_t byCount = (h + 3u) / 4u;
			for (uint32_t by = 0u; by < byCount; ++by) {
				for (uint32_t bx = 0u; bx < bxCount; ++bx) {
					const uint8_t* blk = src + ((size_t)by * bxCount + bx) * 16u;
					for (uint32_t py = 0u; py < 4u; ++py) {
						const uint32_t y = by * 4u + py;
						if (y >= h) break;
						const uint16_t rowBits = (uint16_t)blk[py * 2u] | ((uint16_t)blk[py * 2u + 1u] << 8u);
						uint8_t* row = out.data() + (size_t)y * w;
						for (uint32_t px = 0u; px < 4u; ++px) {
							const uint32_t x = bx * 4u + px;
							if (x >= w) break;
							const uint8_t nib = (uint8_t)((rowBits >> (px * 4u)) & 0xFu);
							row[x] = (uint8_t)((nib << 4u) | nib);
						}
					}
				}
			}
		}

		inline void EncodeBC2AlphaPlaneInPlace(uint8_t* dst, uint32_t w, uint32_t h, const uint8_t* alpha) {
			const uint32_t bxCount = (w + 3u) / 4u;
			const uint32_t byCount = (h + 3u) / 4u;
			for (uint32_t by = 0u; by < byCount; ++by) {
				for (uint32_t bx = 0u; bx < bxCount; ++bx) {
					uint8_t* blk = dst + ((size_t)by * bxCount + bx) * 16u;
					for (uint32_t py = 0u; py < 4u; ++py) {
						const uint32_t y = (std::min)(by * 4u + py, h - 1u);
						const uint8_t* row = alpha + (size_t)y * w;
						uint16_t rowBits = 0u;
						for (uint32_t px = 0u; px < 4u; ++px) {
							const uint32_t x = (std::min)(bx * 4u + px, w - 1u);
							const uint16_t nib = (uint16_t)std::clamp(((int)row[x] * 15 + 127) / 255, 0, 15);
							rowBits |= (uint16_t)(nib << (px * 4u));
						}
						blk[py * 2u]      = (uint8_t)(rowBits & 0xFFu);
						blk[py * 2u + 1u] = (uint8_t)((rowBits >> 8u) & 0xFFu);
					}
					// Leave blk[8..15] (DXT1 RGB color block) untouched.
				}
			}
		}

		inline void DecodeRGBA8AlphaPlane(const uint8_t* src, uint32_t w, uint32_t h, std::vector<uint8_t>& out) {
			const size_t n = (size_t)w * (size_t)h;
			out.resize(n);
			for (size_t i = 0u; i < n; ++i)
				out[i] = src[i * 4u + 3u];
		}

		inline void EncodeRGBA8AlphaPlaneInPlace(uint8_t* dst, uint32_t w, uint32_t h, const uint8_t* alpha) {
			const size_t n = (size_t)w * (size_t)h;
			for (size_t i = 0u; i < n; ++i)
				dst[i * 4u + 3u] = alpha[i];
		}

		inline void DecodeAlphaPlane(Format fmt, const uint8_t* src, uint32_t w, uint32_t h, std::vector<uint8_t>& out) {
			if (fmt == Format::BC3) DecodeBC3AlphaPlane(src, w, h, out);
			else if (fmt == Format::BC2) DecodeBC2AlphaPlane(src, w, h, out);
			else DecodeRGBA8AlphaPlane(src, w, h, out);
		}

		inline void EncodeAlphaPlaneInPlace(Format fmt, uint8_t* dst, uint32_t w, uint32_t h, const uint8_t* alpha) {
			if (fmt == Format::BC3) EncodeBC3AlphaPlaneInPlace(dst, w, h, alpha);
			else if (fmt == Format::BC2) EncodeBC2AlphaPlaneInPlace(dst, w, h, alpha);
			else EncodeRGBA8AlphaPlaneInPlace(dst, w, h, alpha);
		}

		inline float MeasureCoverage(const std::vector<uint8_t>& plane, uint8_t cutoffU8) {
			if (plane.empty()) return 0.0f;
			size_t pass = 0u;
			for (uint8_t a : plane) {
				if (a >= cutoffU8) ++pass;
			}
			return (float)((double)pass / (double)plane.size());
		}

	} // namespace detail

	inline uint8_t QuantizeCutoff(float cutoff) {
		const float c = std::clamp(cutoff, 0.05f, 0.95f);
		return (uint8_t)std::clamp((int)ceilf(c * 255.0f), 1, 254);
	}

	// Strict path predicate for world alpha-tested foliage/trees/bushes/plants/grass.
	// Never matches decals, glass, fences, bark/stumps/trunks, clutter, characters, or architecture.
	// Phase 1: zero heap allocation (stack normalize) + 64-bit FNV-1a direct-mapped memo cache.
	inline bool IsFoliageTexturePath(const char* rawPath) {
		if (!rawPath || !rawPath[0]) return false;

		char buf[512];
		uint64_t h = 14695981039346656037ull;
		size_t len = 0u;
		for (const char* s = rawPath; *s; ++s) {
			unsigned char u = (unsigned char)*s;
			if (u == '/') u = '\\';
			else if (u >= 'A' && u <= 'Z') u = (unsigned char)(u + ('a' - 'A'));
			h ^= (uint64_t)u;
			h *= 1099511628211ull;
			if (len + 1u < sizeof(buf)) buf[len] = (char)u;
			++len;
		}

		struct PathCacheSlot {
			uint64_t hash;
			uint16_t len;
			uint8_t  res;
			uint8_t  valid;
		};
		static constexpr uint32_t kCacheCap = 4096u;
		static PathCacheSlot sCache[kCacheCap] = {};
		const uint32_t idx = (uint32_t)((h ^ (h >> 32)) & (kCacheCap - 1u));
		if (len < 65535u && sCache[idx].valid && sCache[idx].hash == h && sCache[idx].len == (uint16_t)len)
			return sCache[idx].res != 0u;

		std::string heapFallback;
		const char* p = buf;
		if (len + 1u < sizeof(buf)) {
			buf[len] = '\0';
		} else {
			heapFallback.reserve(len);
			for (const char* s = rawPath; *s; ++s) {
				unsigned char u = (unsigned char)*s;
				if (u == '/') u = '\\';
				else if (u >= 'A' && u <= 'Z') u = (unsigned char)(u + ('a' - 'A'));
				heapFallback.push_back((char)u);
			}
			p = heapFallback.c_str();
		}

		bool match = false;
		static const char* const kExcludes[] = {
			"stump", "log", "fallen", "deadwood", "bark", "trunk", "plank", "board", "crate", "sign",
			"bench", "fence", "bridge", "roof", "wall", "door", "floor", "cabin", "house", "lodge",
			"clutter", "furniture", "billboard", "ground", "dirt", "mud", "rock", "stone", "snow",
			"road", "rubble", "debris", "glass", "window", "decal", "blood", "smoke", "particle",
			"hair", "beard", "eyelash", "character", "armor", "clothes", "weapon"
		};
		bool excluded = false;
		for (const char* ex : kExcludes) {
			if (std::strstr(p, ex) != nullptr) { excluded = true; break; }
		}
		if (!excluded) {
			static const char* const kIncludes[] = {
				"\\grass\\", "\\trees\\", "\\flora\\", "\\foliage\\", "\\plants\\", "\\vegetation\\",
				"treeevergreen", "treepine", "treeleaf", "treebranch", "treefrond", "treecanopy",
				"pinetree", "pinebranch", "pineneedle", "evergreen", "foliage", "spruce", "cedar",
				"fern", "shrub", "bush", "joshua", "yucca", "creosote", "sagebrush", "tumbleweed",
				"cactus", "agave", "vine", "ivy", "leaf", "leaves", "frond", "weed", "seagrass", "grass"
			};
			for (const char* inc : kIncludes) {
				if (std::strstr(p, inc) != nullptr) { match = true; break; }
			}
		}

		if (len < 65535u) {
			sCache[idx].hash = h;
			sCache[idx].len = (uint16_t)len;
			sCache[idx].res = match ? 1u : 0u;
			sCache[idx].valid = 1u;
		}
		return match;
	}

	// Per-frame L1 pointer cache for NiSourceTexture* callers (zero ABA risk: stamped by frameSeq).
	inline bool IsFoliageTexture(const void* texKey, const char* rawPath, uint32_t frameSeq) {
		if (!texKey || !rawPath || !rawPath[0]) return false;
		struct TexSlot {
			const void* key;
			uint32_t    frame;
			uint8_t     res;
			uint8_t     pad[3];
		};
		static constexpr uint32_t kTexCap = 2048u;
		static TexSlot sTexCache[kTexCap] = {};
		const uint32_t idx = (((uint32_t)((uintptr_t)texKey >> 4) * 2654435761u) >> 21) & (kTexCap - 1u);
		TexSlot& slot = sTexCache[idx];
		if (slot.key == texKey && slot.frame == frameSeq)
			return slot.res != 0u;
		const bool r = IsFoliageTexturePath(rawPath);
		slot.key = texKey;
		slot.frame = frameSeq;
		slot.res = r ? 1u : 0u;
		return r;
	}

	inline RebuildResult RebuildDdsInPlace(uint8_t* ddsBytes, size_t ddsSize, float alphaCutoff) {
		RebuildResult res = {};
		if (!ddsBytes || ddsSize < 128u) return res;
		if (detail::ReadU32(ddsBytes) != 0x20534444u) return res; // "DDS "
		if (detail::ReadU32(ddsBytes + 4u) != 124u) return res;

		const uint32_t flags    = detail::ReadU32(ddsBytes + 8u);
		const uint32_t height   = detail::ReadU32(ddsBytes + 12u);
		const uint32_t width    = detail::ReadU32(ddsBytes + 16u);
		const uint32_t mipCount = (flags & 0x00020000u) ? detail::ReadU32(ddsBytes + 28u) : 1u;
		const uint32_t caps2    = detail::ReadU32(ddsBytes + 112u);
		if (width == 0u || height == 0u || width > 16384u || height > 16384u || mipCount < 2u || mipCount > 16u)
			return res;
		if ((caps2 & 0x00000200u) || (caps2 & 0x00200000u)) // cubemap or volume texture
			return res;

		const uint32_t pfFlags = detail::ReadU32(ddsBytes + 80u);
		const uint32_t fourCC  = detail::ReadU32(ddsBytes + 84u);
		const uint32_t bitCnt  = detail::ReadU32(ddsBytes + 88u);
		const uint32_t aMask   = detail::ReadU32(ddsBytes + 104u);

		Format fmt = Format::Unsupported;
		size_t dataOffset = 128u;
		if (pfFlags & 0x4u) { // DDPF_FOURCC
			if (fourCC == 0x35545844u) { // "DXT5"
				fmt = Format::BC3;
			} else if (fourCC == 0x33545844u) { // "DXT3"
				fmt = Format::BC2;
			} else if (fourCC == 0x30315844u) { // "DX10"
				if (ddsSize < 148u) return res;
				const uint32_t dxgi      = detail::ReadU32(ddsBytes + 128u);
				const uint32_t resDim    = detail::ReadU32(ddsBytes + 132u);
				const uint32_t miscFlag  = detail::ReadU32(ddsBytes + 136u);
				const uint32_t arraySize = detail::ReadU32(ddsBytes + 140u);
				if (resDim != 3u || (miscFlag & 0x4u) || arraySize != 1u) return res;
				if (dxgi == 77u || dxgi == 78u) fmt = Format::BC3;
				else if (dxgi == 74u || dxgi == 75u) fmt = Format::BC2;
				else if (dxgi == 28u || dxgi == 29u || dxgi == 87u || dxgi == 91u) fmt = Format::RGBA8;
				dataOffset = 148u;
			}
		} else if ((pfFlags & 0x41u) == 0x41u && bitCnt == 32u && aMask == 0xFF000000u) {
			fmt = Format::RGBA8;
		}
		if (fmt == Format::Unsupported) return res;

		// Precompute and validate mip offsets
		struct MipSpan { uint32_t w; uint32_t h; size_t off; size_t bytes; };
		MipSpan mips[16];
		size_t cursor = dataOffset;
		uint32_t mw = width;
		uint32_t mh = height;
		for (uint32_t m = 0u; m < mipCount; ++m) {
			const size_t sz = detail::MipByteSize(fmt, mw, mh);
			if (cursor + sz > ddsSize) return res;
			mips[m] = { mw, mh, cursor, sz };
			cursor += sz;
			mw = (std::max)(1u, mw >> 1u);
			mh = (std::max)(1u, mh >> 1u);
		}

		// Step 1: Decode mip 0 alpha plane only and early-out if not an alpha-cutout texture
		const uint8_t cutoffU8 = QuantizeCutoff(alphaCutoff);
		std::vector<uint8_t> a0;
		detail::DecodeAlphaPlane(fmt, ddsBytes + mips[0].off, width, height, a0);
		size_t pass0 = 0u;
		for (uint8_t v : a0) {
			if (v >= cutoffU8) ++pass0;
		}
		if (pass0 == 0u || pass0 == a0.size()) return res;

		res.width        = width;
		res.height       = height;
		res.cutoffU8     = cutoffU8;
		res.mip0Coverage = (float)((double)pass0 / (double)a0.size());

		// Measure deepest mip's original coverage before overwriting for diagnostic telemetry
		{
			std::vector<uint8_t> oldDeep;
			const MipSpan& deep = mips[mipCount - 1u];
			detail::DecodeAlphaPlane(fmt, ddsBytes + deep.off, deep.w, deep.h, oldDeep);
			res.deepestBeforeCov = detail::MeasureCoverage(oldDeep, cutoffU8);
		}

		// Step 2: Measure mip-0 target coverage on a local region grid (up to 8x8)
		const uint32_t gridX = (width >= 32u) ? 8u : ((width >= 16u) ? 4u : 1u);
		const uint32_t gridY = (height >= 32u) ? 8u : ((height >= 16u) ? 4u : 1u);
		float tgt[64] = {};
		for (uint32_t ry = 0u; ry < gridY; ++ry) {
			const uint32_t y0 = (uint32_t)(((uint64_t)ry * height) / gridY);
			const uint32_t y1 = (uint32_t)(((uint64_t)(ry + 1u) * height) / gridY);
			for (uint32_t rx = 0u; rx < gridX; ++rx) {
				const uint32_t x0 = (uint32_t)(((uint64_t)rx * width) / gridX);
				const uint32_t x1 = (uint32_t)(((uint64_t)(rx + 1u) * width) / gridX);
				size_t hits = 0u;
				size_t cnt  = 0u;
				for (uint32_t y = y0; y < y1; ++y) {
					const uint8_t* row = a0.data() + (size_t)y * width;
					for (uint32_t x = x0; x < x1; ++x) {
						if (row[x] >= cutoffU8) ++hits;
						++cnt;
					}
				}
				tgt[ry * gridX + rx] = cnt ? (float)((double)hits / (double)cnt) : 0.0f;
			}
		}

		// Step 3: Maintain unscaled float alpha chain downsampled 2x2 from mip 0
		std::vector<float> cur(a0.size());
		for (size_t i = 0u; i < a0.size(); ++i)
			cur[i] = (float)a0[i] * (1.0f / 255.0f);
		uint32_t prevW = width;
		uint32_t prevH = height;

		std::vector<float> next;
		std::vector<uint8_t> origMip;
		std::vector<uint8_t> scaled;
		uint32_t mipsModified = 0u;

		for (uint32_t m = 1u; m < mipCount; ++m) {
			const uint32_t cw = mips[m].w;
			const uint32_t ch = mips[m].h;
			next.resize((size_t)cw * (size_t)ch);
			for (uint32_t y = 0u; y < ch; ++y) {
				const uint32_t sy0 = (std::min)(y * 2u, prevH - 1u);
				const uint32_t sy1 = (std::min)(y * 2u + 1u, prevH - 1u);
				const float* r0 = cur.data() + (size_t)sy0 * prevW;
				const float* r1 = cur.data() + (size_t)sy1 * prevW;
				float* dstRow = next.data() + (size_t)y * cw;
				for (uint32_t x = 0u; x < cw; ++x) {
					const uint32_t sx0 = (std::min)(x * 2u, prevW - 1u);
					const uint32_t sx1 = (std::min)(x * 2u + 1u, prevW - 1u);
					dstRow[x] = 0.25f * (r0[sx0] + r0[sx1] + r1[sx0] + r1[sx1]);
				}
			}
			cur.swap(next);
			prevW = cw;
			prevH = ch;

			// Decode authored mip m so we never downgrade healthy or pre-thickened tree/foliage mips
			// (e.g. dilated binary 0/255 tree mips like Nordskog_.dds or Mojave Flora Project pine needles).
			detail::DecodeAlphaPlane(fmt, ddsBytes + mips[m].off, cw, ch, origMip);

			// Step 4: Coarsen region grid so every active region has >= 16x16 texels
			uint32_t gx = gridX;
			uint32_t gy = gridY;
			while (gx > 1u && cw < gx * 16u) gx >>= 1u;
			while (gy > 1u && ch < gy * 16u) gy >>= 1u;
			const uint32_t subX = gridX / gx;
			const uint32_t subY = gridY / gy;

			// Step 5: Per-region non-regression guard + 14-step binary search for s in [1.0, 16.0]
			scaled = origMip;
			bool mipModified = false;
			for (uint32_t ry = 0u; ry < gy; ++ry) {
				const uint32_t y0 = (uint32_t)(((uint64_t)ry * ch) / gy);
				const uint32_t y1 = (uint32_t)(((uint64_t)(ry + 1u) * ch) / gy);
				for (uint32_t rx = 0u; rx < gx; ++rx) {
					const uint32_t x0 = (uint32_t)(((uint64_t)rx * cw) / gx);
					const uint32_t x1 = (uint32_t)(((uint64_t)(rx + 1u) * cw) / gx);

					float tCov = 0.0f;
					for (uint32_t cy = ry * subY; cy < (ry + 1u) * subY; ++cy) {
						for (uint32_t cx = rx * subX; cx < (rx + 1u) * subX; ++cx)
							tCov += tgt[cy * gridX + cx];
					}
					tCov /= (float)(subX * subY);

					const size_t nSub = (size_t)(x1 - x0) * (size_t)(y1 - y0);
					if (tCov <= 0.005f || nSub == 0u) continue;

					// Preserve authored region alpha whenever it already retains >= 92% of mip-0 coverage
					size_t origHits = 0u;
					for (uint32_t y = y0; y < y1; ++y) {
						const uint8_t* oRow = origMip.data() + (size_t)y * cw;
						for (uint32_t x = x0; x < x1; ++x) {
							if (oRow[x] >= cutoffU8) ++origHits;
						}
					}
					const float origCov = (float)((double)origHits / (double)nSub);
					if (origCov >= tCov * 0.92f) continue;

					// Region genuinely collapsed: rescue with scale >= 1.0 (never shrink alpha below box average).
					// Cap rescue scale on tiny deep mips (< 16px) so sparse grass atlases (e.g. 11% mip0 coverage)
					// never jump to 100% opaque solid blocks on 4x4..1x1 mips.
					const bool tinyMip = (cw < 16u || ch < 16u);
					float bestScale = 1.0f;
					float lo = 1.0f;
					float hi = tinyMip ? 4.0f : 16.0f;
					float bestErr = FLT_MAX;
					for (int iter = 0; iter < 14; ++iter) {
						const float mid = 0.5f * (lo + hi);
						size_t hits = 0u;
						for (uint32_t y = y0; y < y1; ++y) {
							const float* row = cur.data() + (size_t)y * cw;
							for (uint32_t x = x0; x < x1; ++x) {
								const float v = std::clamp(row[x] * mid, 0.0f, 1.0f);
								const int q = (int)floorf(v * 255.0f + 0.5f);
								if (q >= (int)cutoffU8) ++hits;
							}
						}
						const float cov = (float)((double)hits / (double)nSub);
						const float err = fabsf(cov - tCov);
						if (hits > 0u && err < bestErr) {
							bestErr   = err;
							bestScale = mid;
						}
						if (cov < tCov) lo = mid;
						else            hi = mid;
					}
					// Uniform-region cliff guard: on tiny mips with low target coverage, cap at a mild boost
					// instead of slamming to 100% opaque (prevents distant grass cards from turning into chalky blocks).
					// If the authored mip already had surviving passing texels, preserve origMip rather than zeroing them out.
					if (bestErr == FLT_MAX) {
						if (origHits > 0u) continue;
						bestScale = (tinyMip && tCov < 0.35f) ? (std::min)(hi, 2.25f) : hi;
					}

					for (uint32_t y = y0; y < y1; ++y) {
						const float* srcRow = cur.data() + (size_t)y * cw;
						uint8_t* dstRow = scaled.data() + (size_t)y * cw;
						for (uint32_t x = x0; x < x1; ++x) {
							const float v = std::clamp(srcRow[x] * bestScale, 0.0f, 1.0f);
							dstRow[x] = (uint8_t)std::clamp((int)floorf(v * 255.0f + 0.5f), 0, 255);
						}
					}
					mipModified = true;
				}
			}

			// Step 6: Re-encode alpha bytes in-place only if at least one region needed rescue (RGB stays bit-identical)
			if (mipModified) {
				detail::EncodeAlphaPlaneInPlace(fmt, ddsBytes + mips[m].off, cw, ch, scaled.data());
				++mipsModified;
			}
		}

		if (mipsModified == 0u) {
			res.deepestAfterCov = res.deepestBeforeCov;
			res.rebuilt         = false;
			res.mipsRebuilt     = 0u;
			return res;
		}

		// Measure deepest mip's decoded coverage after re-encoding
		{
			std::vector<uint8_t> newDeep;
			const MipSpan& deep = mips[mipCount - 1u];
			detail::DecodeAlphaPlane(fmt, ddsBytes + deep.off, deep.w, deep.h, newDeep);
			res.deepestAfterCov = detail::MeasureCoverage(newDeep, cutoffU8);
		}
		res.rebuilt     = true;
		res.mipsRebuilt = mipsModified;
		return res;
	}

	inline RebuildResult RebuildDdsInPlace(std::vector<uint8_t>& ddsBytes, float alphaCutoff) {
		return RebuildDdsInPlace(ddsBytes.data(), ddsBytes.size(), alphaCutoff);
	}

	inline RebuildResult RebuildDdsInPlace(std::vector<char>& ddsBytes, float alphaCutoff) {
		return RebuildDdsInPlace(reinterpret_cast<uint8_t*>(ddsBytes.data()), ddsBytes.size(), alphaCutoff);
	}

} // namespace AlphaCoverageMips
