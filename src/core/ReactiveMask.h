#pragma once

// UNOFFICIAL 2026-10-30 ReactiveMask ([Shaders.TAA.FSR] ReactiveMask, 0 = off; docs/next/ROOT-ASSUMPTIONS-PLAN.md D1: the reactive mask).
// FSR keeps a pixel's history unless its reactive mask says "this changed by itself": NVR's mask held only the first-person weapon, so
// smoke, fire, sparks, glass, decals and every other alpha-blended thing drawn over the world were accumulated like solid walls (they
// trail and smear as the camera moves). AMD's own recipe (ffxFsr2ContextGenerateReactiveMask): the scene before the alpha draws against
// the scene after them; where they differ, the pixel is reactive.
//   - GrassFirst::MainListHook copies the world's colour when the game's main opaque list (RenderBatches(1, 0x25B)) ends, after
//     LinearScene has encoded it back (NoteOpaque);
//   - RenderWorldSceneGraphHook, when the game's world scene ends and its depth is resolved into TESR_DepthBufferWorld (no NVR effect
//     yet; read before that resolve, the depth texture gave 0 everywhere, run 20261030-190111-slotA), copies the colour again and draws mask = largest
//     channel change of c / (1 + c) x ReactiveMask, 0 below ReactiveThreshold, at most ReactiveMax (Build);
//   - the FSR prep shaders keep it only nearer than ReactiveMaxDistance (their own depth): the sky and the distant land are drawn after
//     the main list too (run 20261030-182413-slotA marked them), and no alpha draw writes depth. (A D3D9 pass reads the INTZ world depth
//     as 0 under NVR DXVK, run 20261030-190349-slotA; CombineDepth reads it through the extension too.) (The blended stage alone, 0xB650C0, holds almost none of it:
//     the windows' glow cards and the neon are drawn outside it, run 20261030-183310-slotA, 0.00 %.)
//   - FSRPrep.comp / FSRUpPrep.comp (FSR 2, FSR 3.1, RenderScale v1 and v2) take max(weapon, mask) as the reactive value.
// Off: nothing is copied or drawn and the readers keep the weapon-only mask, as before.
// ReactiveDebug (diagnostic): the mask drawn over the world (before the distance cut). With the F10 profile on: a REACTIVE MASK line every 240 frames (the share of pixels above 0.1, from an occlusion query).

#include "GpuProfiler.h"

namespace ReactiveMask {

	inline IDirect3DTexture9* Opaque = nullptr;		// the colour as the main opaque list left it
	inline IDirect3DSurface9* OpaqueSurface = nullptr;
	inline IDirect3DTexture9* Final = nullptr;		// the colour as the world scene left it
	inline IDirect3DSurface9* FinalSurface = nullptr;
	inline IDirect3DTexture9* Texture = nullptr;	// the mask (r), read by the FSR prep shaders
	inline IDirect3DSurface9* Surface = nullptr;
	inline IDirect3DPixelShader9* PS = nullptr;
	inline IDirect3DPixelShader9* CountPS = nullptr;
	inline IDirect3DPixelShader9* WetFilmPS = nullptr;
	inline IDirect3DQuery9* Query = nullptr;
	inline UINT Width = 0, Height = 0;
	inline D3DFORMAT Format = D3DFMT_UNKNOWN;
	inline UInt32 OpaqueFrame = 0;		// FrameNumber the opaque copy was made in
	// UNOFFICIAL 2026-11-10 (core/RtBlendedLayer.h): another reader of the two copies. WantCopies: make Opaque and Final also with ReactiveMask 0
	// (the mask itself is then not drawn); CopiesFrame: the frame both copies were last made in.
	inline bool WantCopies = false;
	inline UInt32 CopiesFrame = 0;
	inline UInt32 ReadyFrame = 0;		// FrameNumber the mask was made in
	inline UInt32 WetFilmFrame = 0;		// FrameNumber wet/puddle film was folded into the mask
	inline bool Failed = false;
	inline UInt32 StatFrames = 0, StatMade = 0, StatCounted = 0;
	inline double StatShare = 0.0;

	inline float MaxDistance() { return (std::max)(0.0f, TheSettingManager->GetSettingF("Shaders.TAA.FSR", "ReactiveMaxDistance")); }
	inline float Scale() { return (std::max)(0.0f, TheSettingManager->GetSettingF("Shaders.TAA.FSR", "ReactiveMask")); }
	inline UInt32 FrameNumber() { return TheFrameRateManager ? TheFrameRateManager->FrameNumber : 0; }
	// This frame's mask is made (the readers' switch).
	inline bool Ready() { return !Failed && Texture && ReadyFrame == FrameNumber() && (Scale() > 0.0f || WetFilmFrame == FrameNumber()); }

	inline void Release() {
		for (IUnknown** p : { (IUnknown**)&OpaqueSurface, (IUnknown**)&Opaque, (IUnknown**)&FinalSurface, (IUnknown**)&Final, (IUnknown**)&Surface, (IUnknown**)&Texture })
			if (*p) { (*p)->Release(); *p = nullptr; }
		Width = Height = 0;
	}

	inline bool Ensure(IDirect3DDevice9* d, const D3DSURFACE_DESC& t) {
		if (Texture && Width == t.Width && Height == t.Height && Format == t.Format) return true;
		Release();
		auto make = [&](IDirect3DTexture9*& tex, IDirect3DSurface9*& surf, D3DFORMAT f) {
			return SUCCEEDED(d->CreateTexture(t.Width, t.Height, 1, D3DUSAGE_RENDERTARGET, f, D3DPOOL_DEFAULT, &tex, NULL)) && SUCCEEDED(tex->GetSurfaceLevel(0, &surf));
		};
		if (!make(Opaque, OpaqueSurface, t.Format) || !make(Final, FinalSurface, t.Format) || !make(Texture, Surface, D3DFMT_A8R8G8B8)) {
			Logger::Log("[ERROR] ReactiveMask: could not make its %ux%u targets (format %d): off for the session", t.Width, t.Height, (int)t.Format);
			Release();
			Failed = true;
			return false;
		}
		Width = t.Width; Height = t.Height; Format = t.Format;
		Logger::Log("ReactiveMask: %ux%u targets made (scene format %d)", Width, Height, (int)Format);
		return true;
	}

	inline bool Compile(IDirect3DDevice9* d) {
		if (PS) return true;
		// s0 the opaque copy, s1 the final copy, s2 optional GlassMask; c0 x ReactiveMask, y ReactiveMax, z ReactiveThreshold, w glassMaskValid.
		// UNOFFICIAL 2026-12-28: Add a dark-room relative-contrast term (gated on dAbs > 0.012) plus curved GlassMask (.b > 0.5)
		// so semi-transparent glass bottles/pitchers in dim interiors cross DlssBiasMask's 0.45 cutoff and do not dissolve/ghost
		// into the shelf behind them under DLSS motion, while keeping puddles (0.25) and grass (0.40) untouched.
		static const char* kPS =
			"sampler2D O : register(s0); sampler2D C : register(s1); sampler2D G : register(s2); float4 K : register(c0);"
			"float reactive(float2 uv) {"
			"  float3 o = max(tex2D(O, uv).rgb, 0.0f); float3 c = max(tex2D(C, uv).rgb, 0.0f);"
			"  float3 eo = o / (1.0f + o); float3 ec = c / (1.0f + c);"
			"  float3 e = abs(ec - eo);"
			"  float dAbs = max(max(e.r, e.g), e.b);"
			"  float baseL = max(max(eo.r, eo.g), eo.b);"
			"  float dRel = dAbs > 0.012f ? (dAbs / (baseL + 0.08f)) * 2.2f : 0.0f;"
			"  float r = max(dAbs * K.x, dRel);"
			"  if (K.w > 0.5f && tex2D(G, uv).b > 0.5f) r = max(r, 0.85f);"
			"  return r < K.z ? 0.0f : min(r, K.y); }"
			"float4 main(float2 uv : TEXCOORD0) : COLOR0 { float r = reactive(uv); return float4(r, r, r, 1.0f); }"
			"float4 count(float2 uv : TEXCOORD0) : COLOR0 { clip(reactive(uv) - 0.1f); return 0.0f; }";
		auto build = [&](const char* entry, IDirect3DPixelShader9*& out) {
			ID3DXBuffer* code = nullptr; ID3DXBuffer* errors = nullptr;
			const bool ok = SUCCEEDED(D3DXCompileShader(kPS, (UINT)strlen(kPS), NULL, NULL, entry, "ps_2_0", 0, &code, &errors, NULL)) && code &&
				SUCCEEDED(d->CreatePixelShader((const DWORD*)code->GetBufferPointer(), &out));
			if (!ok) Logger::Log("[ERROR] ReactiveMask: the shader '%s' failed (%s): off for the session", entry, errors ? (const char*)errors->GetBufferPointer() : "?");
			if (code) code->Release();
			if (errors) errors->Release();
			return ok;
		};
		if (!build("main", PS) || !build("count", CountPS)) { Failed = true; return false; }
		return true;
	}

	// The main view's target: the screen's size (reflections, menus and other views draw the list into smaller targets).
	inline IDirect3DSurface9* MainTarget(IDirect3DDevice9* d, D3DSURFACE_DESC& t) {
		IDirect3DSurface9* rt0 = nullptr;
		if (FAILED(d->GetRenderTarget(0, &rt0)) || !rt0) return nullptr;
		rt0->GetDesc(&t);
		if (t.Width != TheRenderManager->width || t.Height != TheRenderManager->height) { rt0->Release(); return nullptr; }
		return rt0;
	}

	// GrassFirst::MainListHook, after the game's main list (and LinearScene's re-encode), world context only. True = copied.
	inline bool NoteOpaque(IDirect3DDevice9* d) {
		if (Failed || !(Scale() > 0.0f || WantCopies) || OpaqueFrame == FrameNumber()) return false;
		D3DSURFACE_DESC t = {};
		IDirect3DSurface9* rt0 = MainTarget(d, t);
		if (!rt0) return false;
		const bool ok = Ensure(d, t) && SUCCEEDED(d->StretchRect(rt0, NULL, OpaqueSurface, NULL, D3DTEXF_NONE));
		if (ok) OpaqueFrame = FrameNumber();
		rt0->Release();
		return ok;
	}

	// RenderWorldSceneGraphHook, after the world scene and its depth resolve (before any NVR effect, the weapon and a v2 upscale).
	inline void Build(IDirect3DDevice9* d, IDirect3DTexture9* glassMaskTex = nullptr) {
		const float scale = Scale();
		if (!Failed && !(scale > 0.0f) && WantCopies && OpaqueFrame == FrameNumber() && CopiesFrame != FrameNumber()) {	// (2026-11-10) the copies alone
			D3DSURFACE_DESC ct = {};
			if (IDirect3DSurface9* crt = MainTarget(d, ct)) {
				if (Ensure(d, ct) && SUCCEEDED(d->StretchRect(crt, NULL, FinalSurface, NULL, D3DTEXF_NONE))) CopiesFrame = FrameNumber();
				crt->Release();
			}
			return;
		}
		if (Failed || !(scale > 0.0f) || OpaqueFrame != FrameNumber() || ReadyFrame == FrameNumber()) return;
		D3DSURFACE_DESC t = {};
		IDirect3DSurface9* rt0 = MainTarget(d, t);
		if (!rt0) return;
		if (!Ensure(d, t) || !Compile(d) || FAILED(d->StretchRect(rt0, NULL, FinalSurface, NULL, D3DTEXF_NONE))) { rt0->Release(); return; }
		CopiesFrame = FrameNumber();
		const bool count = GpuTimer::Enabled && (Query || SUCCEEDED(d->CreateQuery(D3DQUERYTYPE_OCCLUSION, &Query)));

		NiDX9RenderState* state = TheRenderManager->renderState;
		IDirect3DVertexShader9* vs = nullptr; IDirect3DPixelShader9* ps = nullptr; IDirect3DVertexDeclaration9* decl = nullptr; DWORD fvf = 0;
		IDirect3DSurface9* zs = nullptr; IDirect3DBaseTexture9* tex[3] = {}; D3DVIEWPORT9 vp = {};
		d->GetVertexShader(&vs); d->GetPixelShader(&ps); d->GetVertexDeclaration(&decl); d->GetFVF(&fvf);
		d->GetDepthStencilSurface(&zs); d->GetTexture(0, &tex[0]); d->GetTexture(1, &tex[1]); d->GetTexture(2, &tex[2]); d->GetViewport(&vp);
		static const D3DRENDERSTATETYPE kRS[] = { D3DRS_ZENABLE, D3DRS_ZWRITEENABLE, D3DRS_ALPHABLENDENABLE, D3DRS_ALPHATESTENABLE, D3DRS_STENCILENABLE,
			D3DRS_SCISSORTESTENABLE, D3DRS_CULLMODE, D3DRS_COLORWRITEENABLE, D3DRS_FILLMODE, D3DRS_SRGBWRITEENABLE, D3DRS_FOGENABLE, D3DRS_CLIPPLANEENABLE };
		const DWORD want[] = { FALSE, FALSE, FALSE, FALSE, FALSE, FALSE, D3DCULL_NONE, 0xFu, D3DFILL_SOLID, FALSE, FALSE, 0 };
		DWORD savedRS[sizeof(kRS) / sizeof(kRS[0])];
		for (unsigned i = 0; i < sizeof(kRS) / sizeof(kRS[0]); i++) { if (FAILED(d->GetRenderState(kRS[i], &savedRS[i]))) savedRS[i] = want[i]; if (savedRS[i] != want[i]) d->SetRenderState(kRS[i], want[i]); }
		static const D3DSAMPLERSTATETYPE kSS[] = { D3DSAMP_MINFILTER, D3DSAMP_MAGFILTER, D3DSAMP_MIPFILTER, D3DSAMP_ADDRESSU, D3DSAMP_ADDRESSV, D3DSAMP_SRGBTEXTURE };
		const DWORD wantS[] = { D3DTEXF_POINT, D3DTEXF_POINT, D3DTEXF_NONE, D3DTADDRESS_CLAMP, D3DTADDRESS_CLAMP, FALSE };
		DWORD savedS[3][sizeof(kSS) / sizeof(kSS[0])];
		for (DWORD s = 0; s < 3; s++)
			for (unsigned i = 0; i < sizeof(kSS) / sizeof(kSS[0]); i++) { if (FAILED(d->GetSamplerState(s, kSS[i], &savedS[s][i]))) savedS[s][i] = wantS[i]; if (savedS[s][i] != wantS[i]) d->SetSamplerState(s, kSS[i], wantS[i]); }
		float savedPS[8] = {};
		d->GetPixelShaderConstantF(0, savedPS, 2);

		d->SetRenderTarget(0, Surface);
		d->SetDepthStencilSurface(NULL);
		const D3DVIEWPORT9 full = { 0, 0, Width, Height, 0.0f, 1.0f };
		d->SetViewport(&full);
		state->SetVertexShader(NULL, false);
		state->SetPixelShader(PS, false);
		d->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1);
		d->SetTexture(0, Opaque);
		d->SetTexture(1, Final);
		d->SetTexture(2, glassMaskTex ? glassMaskTex : Final);
		const float k[4] = { scale, std::clamp(TheSettingManager->GetSettingF("Shaders.TAA.FSR", "ReactiveMax"), 0.0f, 1.0f),
			(std::max)(0.0f, TheSettingManager->GetSettingF("Shaders.TAA.FSR", "ReactiveThreshold")), glassMaskTex ? 1.0f : 0.0f };
		d->SetPixelShaderConstantF(0, k, 1);
		struct V { float x, y, z, w, u, v; };
		const float w = (float)Width, h = (float)Height;
		const V quad[4] = { { -0.5f, -0.5f, 0, 1, 0, 0 }, { w - 0.5f, -0.5f, 0, 1, 1, 0 }, { -0.5f, h - 0.5f, 0, 1, 0, 1 }, { w - 0.5f, h - 0.5f, 0, 1, 1, 1 } };
		d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, sizeof(V));
		ReadyFrame = FrameNumber();
		if (count) {	// the share of pixels above 0.1: drawn again with nothing written, counted
			if (StatFrames + 1 >= 240) {	// the last frame of the period: the last period's answer read, a new one issued
				DWORD pixels = 0;
				if (StatCounted && Query->GetData(&pixels, sizeof(pixels), 0) == S_OK) StatShare = 100.0 * pixels / ((double)Width * Height);
				StatCounted = 1;
				d->SetRenderState(D3DRS_COLORWRITEENABLE, 0);
				state->SetPixelShader(CountPS, false);
				Query->Issue(D3DISSUE_BEGIN);
				d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, sizeof(V));
				Query->Issue(D3DISSUE_END);
				d->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
			}
		}

		for (DWORD s = 0; s < 3; s++) for (unsigned i = 0; i < sizeof(kSS) / sizeof(kSS[0]); i++) if (savedS[s][i] != wantS[i]) d->SetSamplerState(s, kSS[i], savedS[s][i]);
		for (unsigned i = 0; i < sizeof(kRS) / sizeof(kRS[0]); i++) if (savedRS[i] != want[i]) d->SetRenderState(kRS[i], savedRS[i]);
		d->SetPixelShaderConstantF(0, savedPS, 2);
		// [Shaders.TAA.FSR] ReactiveDebug (diagnostic): the mask shown in place of the world (white = reactive), to see what it marks
		if (TheSettingManager->GetSettingI("Shaders.TAA.FSR", "ReactiveDebug") != 0) d->StretchRect(Surface, NULL, rt0, NULL, D3DTEXF_POINT);
		d->SetRenderTarget(0, rt0); rt0->Release();
		d->SetDepthStencilSurface(zs); if (zs) zs->Release();
		d->SetViewport(&vp);
		d->SetTexture(0, tex[0]); if (tex[0]) tex[0]->Release();
		d->SetTexture(1, tex[1]); if (tex[1]) tex[1]->Release();
		d->SetTexture(2, tex[2]); if (tex[2]) tex[2]->Release();
		if (decl) { d->SetVertexDeclaration(decl); decl->Release(); } else d->SetFVF(fvf);
		state->SetVertexShader(vs, false); if (vs) vs->Release();
		state->SetPixelShader(ps, false); if (ps) ps->Release();

		if (GpuTimer::Enabled) {
			StatMade++;
			if (++StatFrames >= 240) {
				Logger::Log("REACTIVE MASK ReactiveMask %.2f: made %u of %u frames; %.2f%% of the screen above 0.1 (the previous period's last frame)",
					scale, StatMade, StatFrames, StatShare);
				StatFrames = StatMade = 0;
			}
		}
	}

	// Fold smooth wet / puddle mirror film (DeferredWetness::FilmTexture) into ReactiveMask::Texture
	// via MAX blend so FSR / TSR under RenderScale < 1 do not smear puddle reflections with ground motion vectors.
	// UNOFFICIAL 2026-12-08: materialTex = CapturedNormals::MaterialTexture (r = the material class), for the grass term below;
	// nullptr = the film only (the 100% path's callers).
	inline void AddWetFilm(IDirect3DDevice9* d, IDirect3DTexture9* filmTex, UINT drawW, UINT drawH, IDirect3DTexture9* materialTex = nullptr) {
		if (!d || !filmTex || Failed || WetFilmFrame == FrameNumber()) return;
		D3DSURFACE_DESC ft = {};
		if (FAILED(filmTex->GetLevelDesc(0, &ft)) || !ft.Width || !ft.Height) return;
		if (!Texture || Width != ft.Width || Height != ft.Height) {
			D3DSURFACE_DESC t = ft;
			if (!Ensure(d, t)) return;
		}
		if (!WetFilmPS) {
			static const char* kWetPS =
				"sampler2D F : register(s0); sampler2D M : register(s1); float4 K : register(c0);"
				"float4 main(float2 uv : TEXCOORD0) : COLOR0 {"
				"  float4 f = tex2D(F, uv);"
				"  float gloss = f.g > 0.001f ? saturate(frac(f.r) / 0.99f) : 0.0f;"
				"  float smooth = saturate(1.0f - f.g * 3.0f);"
				// UNOFFICIAL 2026-12-08: was saturate(gloss * smooth * 1.35) = 1.0 on standing water, past TSR's reactFloor knee (0.45):
				// ~96% of each puddle pixel came from this frame's jittered low-res picture, so puddles shimmered below RenderScale 1.
				// 0.25 stays under the floor and gamma knees: history refreshes faster on wet mirrors (less smear) but is kept.
				"  float r = saturate(gloss * smooth) * 0.25f;"
				// Grass (material class 7; GBufferV2 may add 16) sways in its vertex shader with no motion vectors (ObjectMotion.h), so
				// TSR sees it as still and locks its history for 20-100 frames: over a bright wet puddle each swaying blade left a trail
				// (owner: ghosting "radiates from grass, not bushes"). K.x = grass's reactive value in wet frames (0 = off): no lock.
				"  float m = floor(tex2D(M, uv).r + 0.01f); m = m >= 15.5f ? m - 16.0f : m;"
				"  r = max(r, abs(m - 7.0f) < 0.5f ? K.x : 0.0f);"
				"  return float4(r, r, r, 1.0f); }";
			ID3DXBuffer* code = nullptr; ID3DXBuffer* errors = nullptr;
			const bool ok = SUCCEEDED(D3DXCompileShader(kWetPS, (UINT)strlen(kWetPS), NULL, NULL, "main", "ps_2_0", 0, &code, &errors, NULL)) && code &&
				SUCCEEDED(d->CreatePixelShader((const DWORD*)code->GetBufferPointer(), &WetFilmPS));
			if (code) code->Release();
			if (errors) errors->Release();
			if (!ok) return;
		}
		const bool hadBase = (ReadyFrame == FrameNumber() && Scale() > 0.0f);
		if (!hadBase) d->ColorFill(Surface, NULL, 0);

		NiDX9RenderState* state = TheRenderManager->renderState;
		IDirect3DSurface9* rt0 = nullptr; IDirect3DSurface9* zs = nullptr;
		IDirect3DVertexShader9* vs = nullptr; IDirect3DPixelShader9* ps = nullptr;
		IDirect3DVertexDeclaration9* decl = nullptr; DWORD fvf = 0;
		IDirect3DBaseTexture9* tex0 = nullptr; IDirect3DBaseTexture9* tex1 = nullptr; D3DVIEWPORT9 vp = {};
		float savedC0[4] = {};
		d->GetRenderTarget(0, &rt0); d->GetDepthStencilSurface(&zs);
		d->GetVertexShader(&vs); d->GetPixelShader(&ps); d->GetVertexDeclaration(&decl); d->GetFVF(&fvf);
		d->GetTexture(0, &tex0); d->GetTexture(1, &tex1); d->GetViewport(&vp);
		d->GetPixelShaderConstantF(0, savedC0, 1);

		static const D3DRENDERSTATETYPE kRS[] = { D3DRS_ZENABLE, D3DRS_ZWRITEENABLE, D3DRS_ALPHABLENDENABLE, D3DRS_BLENDOP,
			D3DRS_SRCBLEND, D3DRS_DESTBLEND, D3DRS_ALPHATESTENABLE, D3DRS_STENCILENABLE, D3DRS_SCISSORTESTENABLE,
			D3DRS_CULLMODE, D3DRS_COLORWRITEENABLE, D3DRS_FILLMODE, D3DRS_SRGBWRITEENABLE, D3DRS_FOGENABLE, D3DRS_CLIPPLANEENABLE };
		const DWORD want[] = { FALSE, FALSE, hadBase ? TRUE : FALSE, D3DBLENDOP_MAX,
			D3DBLEND_ONE, D3DBLEND_ONE, FALSE, FALSE, FALSE,
			D3DCULL_NONE, 0xFu, D3DFILL_SOLID, FALSE, FALSE, 0 };
		DWORD savedRS[sizeof(kRS) / sizeof(kRS[0])];
		for (unsigned i = 0; i < sizeof(kRS) / sizeof(kRS[0]); i++) {
			if (FAILED(d->GetRenderState(kRS[i], &savedRS[i]))) savedRS[i] = want[i];
			if (savedRS[i] != want[i]) d->SetRenderState(kRS[i], want[i]);
		}
		static const D3DSAMPLERSTATETYPE kSS[] = { D3DSAMP_MINFILTER, D3DSAMP_MAGFILTER, D3DSAMP_MIPFILTER, D3DSAMP_ADDRESSU, D3DSAMP_ADDRESSV, D3DSAMP_SRGBTEXTURE };
		const DWORD wantS[] = { D3DTEXF_POINT, D3DTEXF_POINT, D3DTEXF_NONE, D3DTADDRESS_CLAMP, D3DTADDRESS_CLAMP, FALSE };
		DWORD savedS[2][sizeof(kSS) / sizeof(kSS[0])];
		for (DWORD s = 0; s < 2; s++) for (unsigned i = 0; i < sizeof(kSS) / sizeof(kSS[0]); i++) {
			if (FAILED(d->GetSamplerState(s, kSS[i], &savedS[s][i]))) savedS[s][i] = wantS[i];
			if (savedS[s][i] != wantS[i]) d->SetSamplerState(s, kSS[i], wantS[i]);
		}

		const UINT rw = (drawW > 0 && drawW <= Width) ? drawW : Width;
		const UINT rh = (drawH > 0 && drawH <= Height) ? drawH : Height;
		d->SetRenderTarget(0, Surface);
		d->SetDepthStencilSurface(NULL);
		const D3DVIEWPORT9 rectVp = { 0, 0, rw, rh, 0.0f, 1.0f };
		d->SetViewport(&rectVp);
		state->SetVertexShader(NULL, false);
		state->SetPixelShader(WetFilmPS, false);
		d->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1);
		d->SetTexture(0, filmTex);
		d->SetTexture(1, materialTex ? materialTex : filmTex);	// without one K.x is 0, so what s1 holds does not matter
		const float k[4] = { materialTex ? 0.4f : 0.0f, 0.0f, 0.0f, 0.0f };
		d->SetPixelShaderConstantF(0, k, 1);
		struct V { float x, y, z, w, u, v; };
		const float wf = (float)rw, hf = (float)rh;
		const float u1 = wf / (float)Width, v1 = hf / (float)Height;
		const V quad[4] = { { -0.5f, -0.5f, 0, 1, 0, 0 }, { wf - 0.5f, -0.5f, 0, 1, u1, 0 }, { -0.5f, hf - 0.5f, 0, 1, 0, v1 }, { wf - 0.5f, hf - 0.5f, 0, 1, u1, v1 } };
		d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, sizeof(V));
		ReadyFrame = FrameNumber();
		WetFilmFrame = FrameNumber();

		for (DWORD s = 0; s < 2; s++) for (unsigned i = 0; i < sizeof(kSS) / sizeof(kSS[0]); i++) if (savedS[s][i] != wantS[i]) d->SetSamplerState(s, kSS[i], savedS[s][i]);
		d->SetPixelShaderConstantF(0, savedC0, 1);
		d->SetTexture(1, tex1); if (tex1) tex1->Release();
		for (unsigned i = 0; i < sizeof(kRS) / sizeof(kRS[0]); i++) if (savedRS[i] != want[i]) d->SetRenderState(kRS[i], savedRS[i]);
		d->SetRenderTarget(0, rt0); if (rt0) rt0->Release();
		d->SetDepthStencilSurface(zs); if (zs) zs->Release();
		d->SetViewport(&vp);
		d->SetTexture(0, tex0); if (tex0) tex0->Release();
		if (decl) { d->SetVertexDeclaration(decl); decl->Release(); } else d->SetFVF(fvf);
		state->SetVertexShader(vs, false); if (vs) vs->Release();
		state->SetPixelShader(ps, false); if (ps) ps->Release();
	}
}
