#pragma once
// UNOFFICIAL 2026-12-27: Automatic per-actor Head-to-Body Skin Color Matching ([Shaders.Skin.Main] MatchBodyToHead).
// In Fallout: New Vegas, FaceGen heads blend BaseMap with per-NPC FaceGenMap0/FaceGenMap1 (.egt complexion/tone maps)
// via 2 * ((2*(fg0 - 0.5) + base) * (2 * fg1)), while body/arm/hand skin meshes often lack matching FaceGen maps or use
// different body-replacer base textures — producing stark neck seams.
// This helper caches skin-filtered sRGB texture averages once per texture (zero per-frame texture locks), records each
// actor's FaceGen-blended head tone by actor refID, and returns a bounded RGB color-match multiplier for that actor's
// body/arm/hand skin draws in both GpuDrivenWorld and D3D9 SkinShader.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <unordered_map>

namespace SkinBodyMatch {

	struct TexSampleKey {
		const void* tex = nullptr;
		bool skinFilter = true;
		bool operator==(const TexSampleKey& o) const { return tex == o.tex && skinFilter == o.skinFilter; }
	};
	struct TexSampleKeyHash {
		size_t operator()(const TexSampleKey& k) const {
			return std::hash<const void*>()(k.tex) ^ (k.skinFilter ? 0x9E3779B9u : 0u);
		}
	};

	struct SrgbAvg {
		float rgb[3] = { 0.5f, 0.5f, 0.5f };
		bool  valid = false;
	};

	struct ActorHeadSkin {
		const void* baseTex = nullptr;
		const void* fg0Tex = nullptr;
		const void* fg1Tex = nullptr;
		bool        hadFaceGen = false;
		float       srgb[3] = { 0.5f, 0.5f, 0.5f };
		bool        valid = false;
	};

	inline std::unordered_map<TexSampleKey, SrgbAvg, TexSampleKeyHash> sTexCache;
	inline std::unordered_map<UInt32, ActorHeadSkin> sActorHeads;
	inline uint32_t sForgetEpoch = 0u;

	inline void Clear() {
		sTexCache.clear();
		sActorHeads.clear();
		sForgetEpoch++;
	}

	inline void ForgetTexture(const void* dTex) {
		if (!dTex) return;
		sForgetEpoch++;
		sTexCache.erase({ dTex, true });
		sTexCache.erase({ dTex, false });
		for (auto it = sActorHeads.begin(); it != sActorHeads.end(); ) {
			if (it->second.baseTex == dTex || it->second.fg0Tex == dTex || it->second.fg1Tex == dTex)
				it = sActorHeads.erase(it);
			else
				++it;
		}
	}

	inline bool IsHeadGeometry(const NiGeometry* g, const BSShaderPPLightingProperty* pp) {
		if (!g) return false;
		if (g->m_pcName) {
			if (!strncmp(g->m_pcName, "FaceGen", 7)) return true;
			if (strstr(g->m_pcName, "Head") && !strstr(g->m_pcName, "Headgear") && !strstr(g->m_pcName, "Headband")) return true;
		}
		const NiAVObject* cur = (const NiAVObject*)g->m_parent;
		for (int depth = 0; cur && depth < 6; depth++) {
			if (cur->m_pcName && !strncmp(cur->m_pcName, "BSFaceGenNiNode", 15)) return true;
			cur = (const NiAVObject*)cur->m_parent;
		}
		// Fallback: FaceGen flag on a non-body mesh name
		if (pp && (pp->ulFlags[0] & BSShaderProperty::FaceGen) && g->m_pcName) {
			if (!strstr(g->m_pcName, "UpperBody") && !strstr(g->m_pcName, "Body") &&
				!strstr(g->m_pcName, "Hand") && !strstr(g->m_pcName, "Arm") && !strstr(g->m_pcName, "Foot"))
				return true;
		}
		return false;
	}

	inline SrgbAvg ReadTextureSrgbGuarded(IDirect3DBaseTexture9* base, bool skinFilter) {
		SrgbAvg out = {};
		IDirect3DTexture9* tex = nullptr;
		if (!base || base->GetType() != D3DRTYPE_TEXTURE ||
			FAILED(base->QueryInterface(__uuidof(IDirect3DTexture9), (void**)&tex)) || !tex)
			return out;

		const DWORD levels = tex->GetLevelCount();
		if (levels == 0) { tex->Release(); return out; }

		// Pick a small mip (8..32 px) so we sample true skin pixels without scanning a 2K texture or collapsing to 1x1 padding.
		DWORD bestLevel = levels - 1;
		D3DSURFACE_DESC bestDesc = {};
		for (DWORD lv = 0; lv < levels; ++lv) {
			D3DSURFACE_DESC d = {};
			if (FAILED(tex->GetLevelDesc(lv, &d))) continue;
			const bool cpuLockable = (d.Pool == D3DPOOL_MANAGED || d.Pool == D3DPOOL_SYSTEMMEM ||
				(d.Pool == D3DPOOL_DEFAULT && (d.Usage & D3DUSAGE_DYNAMIC) != 0u));
			if (!cpuLockable) { tex->Release(); return out; }
			bestLevel = lv;
			bestDesc = d;
			if (d.Width <= 32 && d.Height <= 32) break;
		}
		if (bestDesc.Width == 0 || bestDesc.Height == 0) {
			tex->Release();
			return out;
		}

		D3DLOCKED_RECT locked = {};
		if (SUCCEEDED(tex->LockRect(bestLevel, &locked, nullptr, D3DLOCK_READONLY | D3DLOCK_NO_DIRTY_UPDATE)) && locked.pBits) {
			__try {
				auto from565 = [](uint16_t c, float o[3]) {
					o[0] = ((c >> 11) & 31u) / 31.0f;
					o[1] = ((c >> 5) & 63u) / 63.0f;
					o[2] = (c & 31u) / 31.0f;
				};
				double filtSum[3] = { 0.0, 0.0, 0.0 }, allSum[3] = { 0.0, 0.0, 0.0 };
				uint32_t filtCnt = 0, allCnt = 0;

				auto accum = [&](float r, float g, float b) {
					allSum[0] += r; allSum[1] += g; allSum[2] += b; allCnt++;
					if (skinFilter) {
						const float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
						// Exclude near-black UV borders/eyes/mouth holes, pure white background, and strongly blue/green non-skin pixels.
						if (lum >= 0.10f && lum <= 0.94f && r >= b * 0.80f && !(g > r * 1.15f && g > b * 1.15f)) {
							filtSum[0] += r; filtSum[1] += g; filtSum[2] += b; filtCnt++;
						}
					} else {
						filtSum[0] += r; filtSum[1] += g; filtSum[2] += b; filtCnt++;
					}
				};

				const uint8_t* bits = (const uint8_t*)locked.pBits;
				const UINT w = bestDesc.Width, h = bestDesc.Height;
				const bool dxt = (bestDesc.Format == D3DFMT_DXT1 || bestDesc.Format == D3DFMT_DXT2 ||
					bestDesc.Format == D3DFMT_DXT3 || bestDesc.Format == D3DFMT_DXT4 || bestDesc.Format == D3DFMT_DXT5);

				if (dxt) {
					const UINT bw = (std::max)(1u, (w + 3u) / 4u);
					const UINT bh = (std::max)(1u, (h + 3u) / 4u);
					const UINT blockBytes = (bestDesc.Format == D3DFMT_DXT1) ? 8u : 16u;
					const UINT colorOff = (bestDesc.Format == D3DFMT_DXT1) ? 0u : 8u;
					const UINT x0 = (!skinFilter && bw >= 4u) ? (bw / 4u) : 0u;
					const UINT x1 = (!skinFilter && bw >= 4u) ? (bw - bw / 4u) : bw;
					const UINT y0 = (!skinFilter && bh >= 4u) ? (bh / 4u) : 0u;
					const UINT y1 = (!skinFilter && bh >= 4u) ? (bh - bh / 4u) : bh;
					for (UINT by = y0; by < y1; ++by) {
						const uint8_t* row = bits + (size_t)by * (size_t)locked.Pitch;
						for (UINT bx = x0; bx < x1; ++bx) {
							const uint8_t* blk = row + (size_t)bx * blockBytes + colorOff;
							uint16_t raw0 = 0, raw1 = 0;
							memcpy(&raw0, blk, 2);
							memcpy(&raw1, blk + 2, 2);
							float c0[3], c1[3];
							from565(raw0, c0);
							from565(raw1, c1);
							accum(0.5f * (c0[0] + c1[0]), 0.5f * (c0[1] + c1[1]), 0.5f * (c0[2] + c1[2]));
						}
					}
				} else if (bestDesc.Format == D3DFMT_A8R8G8B8 || bestDesc.Format == D3DFMT_X8R8G8B8 ||
					bestDesc.Format == D3DFMT_A8B8G8R8 || bestDesc.Format == D3DFMT_X8B8G8R8 ||
					bestDesc.Format == D3DFMT_R8G8B8 || bestDesc.Format == D3DFMT_R5G6B5 ||
					bestDesc.Format == D3DFMT_A1R5G5B5 || bestDesc.Format == D3DFMT_X1R5G5B5) {
					const bool rgbaOrder = (bestDesc.Format == D3DFMT_A8B8G8R8 || bestDesc.Format == D3DFMT_X8B8G8R8);
					const bool is16 = (bestDesc.Format == D3DFMT_R5G6B5 || bestDesc.Format == D3DFMT_A1R5G5B5 || bestDesc.Format == D3DFMT_X1R5G5B5);
					const UINT bpp = is16 ? 2u : (bestDesc.Format == D3DFMT_R8G8B8 ? 3u : 4u);
					const UINT x0 = (!skinFilter && w >= 8u) ? (w / 4u) : 0u;
					const UINT x1 = (!skinFilter && w >= 8u) ? (w - w / 4u) : w;
					const UINT y0 = (!skinFilter && h >= 8u) ? (h / 4u) : 0u;
					const UINT y1 = (!skinFilter && h >= 8u) ? (h - h / 4u) : h;
					for (UINT y = y0; y < y1; ++y) {
						const uint8_t* row = bits + (size_t)y * (size_t)locked.Pitch;
						for (UINT x = x0; x < x1; ++x) {
							const uint8_t* px = row + (size_t)x * bpp;
							if (bestDesc.Format == D3DFMT_R5G6B5) {
								uint16_t raw = 0; memcpy(&raw, px, 2);
								float c[3]; from565(raw, c);
								accum(c[0], c[1], c[2]);
							} else if (is16) {
								uint16_t raw = 0; memcpy(&raw, px, 2);
								accum(((raw >> 10) & 31u) / 31.0f, ((raw >> 5) & 31u) / 31.0f, (raw & 31u) / 31.0f);
							} else if (rgbaOrder) {
								accum(px[0] / 255.0f, px[1] / 255.0f, px[2] / 255.0f);
							} else {
								accum(px[2] / 255.0f, px[1] / 255.0f, px[0] / 255.0f);
							}
						}
					}
				}

				if (filtCnt >= (allCnt / 10u) && filtCnt > 0u) {
					for (int i = 0; i < 3; ++i) out.rgb[i] = (float)(filtSum[i] / (double)filtCnt);
					out.valid = true;
				} else if (allCnt > 0u) {
					for (int i = 0; i < 3; ++i) out.rgb[i] = (float)(allSum[i] / (double)allCnt);
					out.valid = true;
				}
			} __finally {
				tex->UnlockRect(bestLevel);
			}
		}
		tex->Release();
		return out;
	}

	inline SrgbAvg SampleTextureSrgbSeh(IDirect3DBaseTexture9* base, bool skinFilter) {
		__try {
			return ReadTextureSrgbGuarded(base, skinFilter);
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			return {};
		}
	}

	inline const SrgbAvg& GetTextureSrgb(IDirect3DBaseTexture9* d3d, bool skinFilter) {
		static const SrgbAvg kEmpty = {};
		if (!d3d) return kEmpty;
		const TexSampleKey key = { d3d, skinFilter };
		auto it = sTexCache.find(key);
		if (it != sTexCache.end()) return it->second;
		if (sTexCache.size() > 4096u) sTexCache.clear();
		return sTexCache.emplace(key, SampleTextureSrgbSeh(d3d, skinFilter)).first->second;
	}

	inline bool ComputeAverageFromBgra(const uint8_t* bits, UINT pitch, UINT w, UINT h, bool skinFilter, float outSrgb[3]) {
		if (!bits || w == 0u || h == 0u) return false;
		double filtSum[3] = { 0.0, 0.0, 0.0 }, allSum[3] = { 0.0, 0.0, 0.0 };
		uint32_t filtCnt = 0, allCnt = 0;
		const UINT x0 = (!skinFilter && w >= 8u) ? (w / 4u) : 0u;
		const UINT x1 = (!skinFilter && w >= 8u) ? (w - w / 4u) : w;
		const UINT y0 = (!skinFilter && h >= 8u) ? (h / 4u) : 0u;
		const UINT y1 = (!skinFilter && h >= 8u) ? (h - h / 4u) : h;
		for (UINT y = y0; y < y1; ++y) {
			const uint8_t* row = bits + (size_t)y * (size_t)pitch;
			for (UINT x = x0; x < x1; ++x) {
				const uint8_t* px = row + (size_t)x * 4u;
				const float r = px[2] / 255.0f, g = px[1] / 255.0f, b = px[0] / 255.0f;
				allSum[0] += r; allSum[1] += g; allSum[2] += b; allCnt++;
				if (skinFilter) {
					const float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
					if (lum >= 0.10f && lum <= 0.94f && r >= b * 0.80f && !(g > r * 1.15f && g > b * 1.15f)) {
						filtSum[0] += r; filtSum[1] += g; filtSum[2] += b; filtCnt++;
					}
				} else {
					filtSum[0] += r; filtSum[1] += g; filtSum[2] += b; filtCnt++;
				}
			}
		}
		if (filtCnt >= (allCnt / 10u) && filtCnt > 0u) {
			for (int i = 0; i < 3; ++i) outSrgb[i] = (float)(filtSum[i] / (double)filtCnt);
			return true;
		}
		if (allCnt > 0u) {
			for (int i = 0; i < 3; ++i) outSrgb[i] = (float)(allSum[i] / (double)allCnt);
			return true;
		}
		return false;
	}

	inline void StoreTextureSrgb(const void* d3d, bool skinFilter, const float srgb[3]) {
		if (!d3d) return;
		if (sTexCache.size() > 4096u) sTexCache.clear();
		SrgbAvg avg = {};
		avg.rgb[0] = srgb[0]; avg.rgb[1] = srgb[1]; avg.rgb[2] = srgb[2];
		avg.valid = true;
		sTexCache[{ d3d, skinFilter }] = avg;
	}

	inline IDirect3DBaseTexture9* PropTexD3D(const BSShaderPPLightingProperty* pp, int set, int idx) {
		if (!pp) return nullptr;
		NiSourceTexture** arr = pp->ppTextures[set];
		if (!arr || (uintptr_t)arr < 0x10000u) return nullptr;
		NiSourceTexture* st = arr[idx];
		if (!st || (uintptr_t)st < 0x10000u || !st->rendererData || (uintptr_t)st->rendererData < 0x10000u) return nullptr;
		return st->rendererData->dTexture;
	}

	inline bool EvalSkinSrgb(const BSShaderPPLightingProperty* pp, float outSrgb[3],
		const void*& outBase, const void*& outFg0, const void*& outFg1, bool& outHasFg)
	{
		outBase = outFg0 = outFg1 = nullptr;
		outHasFg = false;
		if (!pp) return false;
		IDirect3DBaseTexture9* baseD3d = PropTexD3D(pp, 0, 0);
		if (!baseD3d) return false;
		const SrgbAvg& base = GetTextureSrgb(baseD3d, true);
		if (!base.valid) return false;
		outBase = baseD3d;

		const bool isFg = (pp->ulFlags[0] & BSShaderProperty::FaceGen) != 0u;
		IDirect3DBaseTexture9* fg0D3d = isFg ? PropTexD3D(pp, 0, 1) : nullptr;
		IDirect3DBaseTexture9* fg1D3d = isFg ? PropTexD3D(pp, 1, 1) : nullptr;
		if (fg0D3d && fg1D3d) {
			const SrgbAvg& fg0 = GetTextureSrgb(fg0D3d, false);
			const SrgbAvg& fg1 = GetTextureSrgb(fg1D3d, false);
			if (fg0.valid && fg1.valid) {
				outFg0 = fg0D3d;
				outFg1 = fg1D3d;
				outHasFg = true;
				// Exact SkinTemplate.hlsl FaceGen blend: 2 * ((2*(fg0 - 0.5) + base) * (2 * fg1))
				for (int i = 0; i < 3; ++i) {
					const float v = 2.0f * ((2.0f * (fg0.rgb[i] - 0.5f) + base.rgb[i]) * (2.0f * fg1.rgb[i]));
					outSrgb[i] = std::clamp(v, 0.06f, 1.0f);
				}
				return true;
			}
		}
		for (int i = 0; i < 3; ++i) outSrgb[i] = std::clamp(base.rgb[i], 0.06f, 1.0f);
		return true;
	}

	inline void ObserveHead(UInt32 actorRefId, const BSShaderPPLightingProperty* pp) {
		if (!actorRefId || !pp) return;
		IDirect3DBaseTexture9* baseD3d = PropTexD3D(pp, 0, 0);
		const bool isFg = (pp->ulFlags[0] & BSShaderProperty::FaceGen) != 0u;
		IDirect3DBaseTexture9* fg0D3d = isFg ? PropTexD3D(pp, 0, 1) : nullptr;
		IDirect3DBaseTexture9* fg1D3d = isFg ? PropTexD3D(pp, 1, 1) : nullptr;

		auto it = sActorHeads.find(actorRefId);
		if (it != sActorHeads.end() && it->second.valid &&
			it->second.baseTex == baseD3d && it->second.fg0Tex == fg0D3d && it->second.fg1Tex == fg1D3d)
			return;

		if (sActorHeads.size() > 2048u) sActorHeads.clear();
		ActorHeadSkin rec = {};
		if (EvalSkinSrgb(pp, rec.srgb, rec.baseTex, rec.fg0Tex, rec.fg1Tex, rec.hadFaceGen)) {
			rec.valid = true;
			sActorHeads[actorRefId] = rec;
		}
	}

	inline void ComputeBodyTint(UInt32 actorRefId, const BSShaderPPLightingProperty* pp, float strength, float outTint[3]) {
		outTint[0] = outTint[1] = outTint[2] = 1.0f;
		if (strength <= 0.001f || !actorRefId || !pp) return;
		const auto it = sActorHeads.find(actorRefId);
		if (it == sActorHeads.end() || !it->second.valid) return;

		float bodySrgb[3] = {};
		const void* b = nullptr; const void* f0 = nullptr; const void* f1 = nullptr; bool hfg = false;
		if (!EvalSkinSrgb(pp, bodySrgb, b, f0, f1, hfg)) return;

		const float s = std::clamp(strength, 0.0f, 1.0f);
		for (int i = 0; i < 3; ++i) {
			const float ratio = std::clamp(it->second.srgb[i] / (std::max)(bodySrgb[i], 0.08f), 0.45f, 1.85f);
			outTint[i] = 1.0f + (ratio - 1.0f) * s;
		}
	}

} // namespace SkinBodyMatch
