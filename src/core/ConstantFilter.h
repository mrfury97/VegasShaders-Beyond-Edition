#pragma once

// UNOFFICIAL redundant shader-constant filter ([Main.Main.Performance] SkipRedundantConstants).
//
// The draw-stats measuring build (HANDOFF "MEASURING BUILD RESULT", 2026-10-06) found the game CPU-bound indoors by its
// own draw submission (RCHangar: 10 ms submitting about 5500 draws), with 24.6K SetPixelShaderConstantF calls per frame of
// which 88% set exactly the values the device already held (98% of the registers), and 35% of the vertex ones. Each call
// still costs a trip through the D3D9 runtime and driver. Here every upload is compared with a copy of what the device
// holds and dropped when nothing changes, so the device ends up in the same state: the picture cannot change.
//
// The copy is only trusted while every write to the device's float constants comes through these two calls:
//  - IDirect3DStateBlock9::Apply (D3DX effects restore the state they saved at End) and IDirect3DDevice9::Reset wipe it;
//  - between BeginStateBlock and EndStateBlock the calls are recorded, not applied: passed through, copy untouched;
//  - a call from another thread than the one that draws the frames (the loading screen's) never touches the copy: it
//    only counts itself, and the frame thread then passes every call through and forgets what it sets until no such
//    call has come for 30 frames; then the copy starts again from empty. (The copy has no lock: only the frame thread
//    reads or writes it.) Until 2026-10-06 the first such call turned the filter off until restart, so it never ran
//    after the first loading screen.
// Hooked on the function bodies (Detours), not in the device's vtable: the native D3D9 runtime rewrites the vtable
// every frame (measuring build's lesson).
#include "LinearPreDecode.h"	// UNOFFICIAL 2026-10-17 LinearPreDecode: decodes the lit objects' colour constants here
#include "DrawState.h"	// UNOFFICIAL 2026-11-04 DrawStateTracking: the pixel shader and lost-state events
#include <intrin.h>	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): __readfsdword (Tid) and the SSE2 compare (RedundantLean)
#include <emmintrin.h>
#include "LeanHooks.h"	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): the master switch every lean path below branches on
#include "DxvkCompute.h"	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): the read from the filter's copy is for the DXVK fork only

namespace ConstantFilter {

	typedef HRESULT(STDMETHODCALLTYPE* SetConstantsFn)(IDirect3DDevice9*, UINT, const float*, UINT);
	typedef HRESULT(STDMETHODCALLTYPE* ResetFn)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);
	typedef HRESULT(STDMETHODCALLTYPE* DeviceFn)(IDirect3DDevice9*);
	typedef HRESULT(STDMETHODCALLTYPE* EndStateBlockFn)(IDirect3DDevice9*, IDirect3DStateBlock9**);
	typedef HRESULT(STDMETHODCALLTYPE* ApplyFn)(IDirect3DStateBlock9*);
	typedef HRESULT(STDMETHODCALLTYPE* SetPixelShaderFn)(IDirect3DDevice9*, IDirect3DPixelShader9*);

	enum { Registers = 256 };
	struct Copy {
		float value[Registers][4];
		bool known[Registers];
	};

	inline bool Installed = false;
	inline bool Enabled = false;		// the setting, read each frame
	inline bool Broken = false;			// the detours failed: off for good
	inline bool Hooked = false;			// the detours are in (ManyLampsOnePass needs the pixel hook, PixelWriteAfter)
	inline bool Recording = false;		// between BeginStateBlock and EndStateBlock
	inline DWORD Thread = 0;			// the thread that draws the frames (BeginFrame's)
	inline volatile LONG ForeignTick = 0;	// counts calls from another thread
	inline LONG SeenForeignTick = 0;	// the last ForeignTick the frame thread has seen
	inline bool Foreign = false;		// another thread called lately: pass through, forget, until 30 quiet frames
	inline unsigned QuietFrames = 0;
	inline Copy Vertex = {}, Pixel = {};
	inline SetConstantsFn OrigVertex = nullptr, OrigPixel = nullptr;
	inline ResetFn OrigReset = nullptr;
	inline DeviceFn OrigBeginStateBlock = nullptr;
	inline EndStateBlockFn OrigEndStateBlock = nullptr;
	inline ApplyFn OrigApply = nullptr;
	inline SetPixelShaderFn OrigSetPixelShader = nullptr;
	inline unsigned StatFrames = 0;
	inline double StatVertexCalls = 0, StatVertexSkipped = 0, StatPixelCalls = 0, StatPixelSkipped = 0, StatWipes = 0;
	inline unsigned StatPauses = 0;		// times another thread paused it (since start)
	// UNOFFICIAL ShaderWarmUp2 (ShaderWarmUp2.h, 2026-10-18): told about every pixel shader set (it tracks the drawing setup) and
	// every state block applied / reset (its copy of the device state is then read back). Null unless that feature is on.
	inline void (*PixelShaderObserver)(IDirect3DPixelShader9*) = nullptr;
	inline void (*StateLostObserver)() = nullptr;
	inline void (*BeforeResetObserver)() = nullptr;
	inline void (*AfterResetObserver)(bool succeeded) = nullptr;
	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): the lean paths' F10 self-check counters (sampled, bench only) and the TEB check.
	inline bool TidOk = false;			// fs:[24h] == GetCurrentThreadId() on the frame thread (checked each frame in BeginFrame)
	inline unsigned LeanTickFilter = 0, LeanTickCopy = 0, LeanTickRestore = 0;
	inline unsigned StatLeanChecks = 0, StatLeanMismatches = 0;	// RedundantLean against Redundant's answer
	inline unsigned StatRestores = 0, StatRestoreChecks = 0, StatRestoreMismatches = 0;	// PreDecodeRestore
	inline unsigned StatCopyHits = 0, StatCopyMisses = 0, StatCopySeeds = 0, StatCopyChecks = 0, StatCopyMismatches = 0;	// PreDecodeReadLean

	inline void Wipe() {
		memset(Vertex.known, 0, sizeof(Vertex.known));
		memset(Pixel.known, 0, sizeof(Pixel.known));
		StatWipes += 1;
	}

	// True when the call can be dropped; otherwise the copy is updated to what the call sets.
	inline bool Redundant(Copy& copy, UINT start, const float* data, UINT count) {
		if (!data || start >= Registers || start + count > Registers) {
			// Out of the copy's range: let it through and forget what it covers.
			for (UINT i = start; i < Registers && i < start + count; i++) copy.known[i] = false;
			return false;
		}
		bool same = true;
		for (UINT i = 0; i < count; i++) {
			if (!copy.known[start + i] || memcmp(copy.value[start + i], data + i * 4, sizeof(float) * 4) != 0) { same = false; break; }
		}
		if (same) return count > 0;
		memcpy(copy.value[start], data, sizeof(float) * 4 * count);
		for (UINT i = 0; i < count; i++) copy.known[start + i] = true;
		return false;
	}

	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): the thread id from the TEB (fs:[24h]), which is all GetCurrentThreadId does on x86
	// Windows and Wine: the same number without the import call. BeginFrame compares the two each frame; until then, or if they differ, the import.
	__forceinline DWORD Tid() { return TidOk ? __readfsdword(0x24) : GetCurrentThreadId(); }
	__forceinline bool FrameThread(DWORD tid) { return !Recording && Thread && tid == Thread; }	// PreDecodeThread() for the caller's tid

	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): Redundant with a 16-byte SSE2 compare (pcmpeqd + pmovmskb == 0xFFFF is bitwise, as
	// memcmp is) and an inline copy from the first difference (no CRT memcpy / memset). Exact: same answer; the registers before the first
	// difference are known and equal already, so the copy and known[] end byte-identical to Redundant's. Out of range: Redundant itself.
	__declspec(noinline) inline bool RedundantOutOfRange(Copy& copy, UINT start, const float* data, UINT count) { return Redundant(copy, start, data, count); }
	__forceinline bool RedundantLean(Copy& copy, UINT start, const float* data, UINT count) {
		if (!data || start >= Registers || start + count > Registers) return RedundantOutOfRange(copy, start, data, count);
		const __m128i* src = reinterpret_cast<const __m128i*>(data);
		__m128i* dst = reinterpret_cast<__m128i*>(copy.value[start]);	// (unaligned loads / stores: neither side is 16-byte aligned)
		bool* known = copy.known + start;
		UINT i = 0;
		while (i < count && known[i] && _mm_movemask_epi8(_mm_cmpeq_epi32(_mm_loadu_si128(src + i), _mm_loadu_si128(dst + i))) == 0xFFFF) i++;
		if (i == count) return count > 0;
		for (; i < count; i++) { _mm_storeu_si128(dst + i, _mm_loadu_si128(src + i)); known[i] = true; }
		return false;
	}
	// F10 self-check (1 call in 64, bench only): Redundant's answer worked out read-only first, then the copy checked after the lean call.
	__declspec(noinline) inline bool RedundantLeanChecked(Copy& copy, UINT start, const float* data, UINT count) {
		const bool inRange = data && start < Registers && start + count <= Registers;
		bool expect = inRange && count > 0;
		for (UINT i = 0; expect && i < count; i++) expect = copy.known[start + i] && !memcmp(copy.value[start + i], data + i * 4, sizeof(float) * 4);
		const bool result = RedundantLean(copy, start, data, count);
		bool bad = result != expect;
		for (UINT i = 0; inRange && !bad && i < count; i++) bad = !copy.known[start + i] || memcmp(copy.value[start + i], data + i * 4, sizeof(float) * 4) != 0;
		StatLeanChecks++;
		if (bad) StatLeanMismatches++;
		return result;
	}
	__forceinline bool RedundantLeanOrChecked(Copy& copy, UINT start, const float* data, UINT count) {
		if (GpuTimer::Enabled && (++LeanTickFilter & 63) == 0) return RedundantLeanChecked(copy, start, data, count);
		return RedundantLean(copy, start, data, count);
	}

	// 1: filter the call; 0: pass it through and forget the registers it sets; -1: pass it through, copy untouched.
	inline int Use() {
		if (Recording) return -1;
		const DWORD thread = GetCurrentThreadId();
		if (!Thread) return -1;
		if (thread != Thread) {
			InterlockedIncrement(&ForeignTick);
			return -1;
		}
		if (!Enabled || Broken) return 0;
		if (Foreign || ForeignTick != SeenForeignTick) { if (!Foreign) StatPauses++; Foreign = true; return 0; }
		return 1;
	}

	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): Use() statement for statement, same order and side effects, with the caller's Tid().
	__forceinline int UseLean(DWORD thread) {
		if (Recording) return -1;
		if (!Thread) return -1;
		if (thread != Thread) {
			InterlockedIncrement(&ForeignTick);
			return -1;
		}
		if (!Enabled || Broken) return 0;
		if (Foreign || ForeignTick != SeenForeignTick) { if (!Foreign) StatPauses++; Foreign = true; return 0; }
		return 1;
	}

	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): today's HookVertex (LeanHooks off), unchanged.
	__declspec(noinline) inline HRESULT STDMETHODCALLTYPE HookVertexToday(IDirect3DDevice9* self, UINT start, const float* data, UINT count) {
		const int use = Use();
		if (use > 0) {
			if (GpuTimer::Enabled) StatVertexCalls += 1;
			if (Redundant(Vertex, start, data, count)) { if (GpuTimer::Enabled) StatVertexSkipped += 1; return D3D_OK; }
		}
		else if (use == 0) for (UINT i = start; i < Registers && i < start + count; i++) Vertex.known[i] = false;
		return OrigVertex(self, start, data, count);
	}

	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): the F10 counters' += 1 out of line in the lean bodies (same values; a double add inline
	// made MSVC realign every lean hook's stack frame).
	__declspec(noinline) inline void LeanCount(double& stat) { stat += 1; }

	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): today's HookVertex body with the TEB thread id and RedundantLean inlined: the same
	// skip decisions, copy and OrigVertex calls (the counters and the use == 0 forget loop as today).
	__declspec(noinline) inline HRESULT STDMETHODCALLTYPE HookVertexLean(IDirect3DDevice9* self, UINT start, const float* data, UINT count) {
		const int use = UseLean(Tid());
		if (use > 0) {
			if (GpuTimer::Enabled) LeanCount(StatVertexCalls);
			if (RedundantLeanOrChecked(Vertex, start, data, count)) { if (GpuTimer::Enabled) LeanCount(StatVertexSkipped); return D3D_OK; }
		}
		else if (use == 0) for (UINT i = start; i < Registers && i < start + count; i++) Vertex.known[i] = false;
		return OrigVertex(self, start, data, count);
	}

	inline HRESULT STDMETHODCALLTYPE HookVertex(IDirect3DDevice9* self, UINT start, const float* data, UINT count) {
		if (!LeanHooks::On) return HookVertexToday(self, start, data, count);
		return HookVertexLean(self, start, data, count);	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x)
	}

	// The filter and the upload (HookPixel's body before LinearPreDecode). (2026-11-30: today's, run while LeanHooks is off.)
	inline HRESULT SendPixelToday(IDirect3DDevice9* self, UINT start, const float* data, UINT count) {
		const int use = Use();
		if (use > 0) {
			if (GpuTimer::Enabled) StatPixelCalls += 1;
			if (Redundant(Pixel, start, data, count)) { if (GpuTimer::Enabled) StatPixelSkipped += 1; return D3D_OK; }
		}
		else if (use == 0) for (UINT i = start; i < Registers && i < start + count; i++) Pixel.known[i] = false;
		return OrigPixel(self, start, data, count);
	}

	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): SendPixelToday with the caller's thread id and RedundantLean: the same skip
	// decisions, copy and OrigPixel calls (the counters and the use == 0 forget loop as today).
	__forceinline HRESULT SendPixelLean(IDirect3DDevice9* self, UINT start, const float* data, UINT count, DWORD tid) {
		const int use = UseLean(tid);
		if (use > 0) {
			if (GpuTimer::Enabled) LeanCount(StatPixelCalls);
			if (RedundantLeanOrChecked(Pixel, start, data, count)) { if (GpuTimer::Enabled) LeanCount(StatPixelSkipped); return D3D_OK; }
		}
		else if (use == 0) for (UINT i = start; i < Registers && i < start + count; i++) Pixel.known[i] = false;
		return OrigPixel(self, start, data, count);
	}
	__declspec(noinline) inline HRESULT SendPixelLeanCall(IDirect3DDevice9* self, UINT start, const float* data, UINT count) {
		return SendPixelLean(self, start, data, count, Tid());
	}

	inline HRESULT SendPixel(IDirect3DDevice9* self, UINT start, const float* data, UINT count) {
		if (LeanHooks::On) return SendPixelLeanCall(self, start, data, count);	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): see SendPixelLean
		return SendPixelToday(self, start, data, count);
	}

	// UNOFFICIAL 2026-10-17 LinearPreDecode (core/LinearPreDecode.h): true on the frame thread outside state-block recording.
	inline bool PreDecodeThread() { return !Recording && Thread && GetCurrentThreadId() == Thread; }

	// The decoded copy of game value v (register r: c1, c3-c12) into c(63 + r), unless the copy there was made from exactly v.
	inline void PreDecodeCopy(IDirect3DDevice9* self, UINT r, const float* v) {
		using namespace LinearPreDecode;
		if (CopiesValid && CopyGamma == Gamma && CopySoftenAmbientChroma == SoftenAmbientChroma && SourceKnown[r] && !memcmp(Source[r], v, sizeof(float) * 4)) return;
		float d[4];
		DecodeRegFast(r, d, v, Gamma);
		if (LeanHooks::On) KeepDecoded(r, d);	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): kept for PreDecodeRestore (no output change)
		SendPixel(self, CopyBase + r, d, 1);
		memcpy(Source[r], v, sizeof(float) * 4);
		SourceKnown[r] = true;
		StatCopies++;
	}

	// UNOFFICIAL 2026-10-21 PreDecodeCache: the decoded copies of one call (or one refresh) go up in one upload per run of consecutive
	// registers (c66-c75 in one piece when the game sends c3-c12 together) instead of one upload per register; the device ends with
	// the same values. A copy whose source did not change is left out, as in PreDecodeCopy.
	struct PreDecodeRun {
		IDirect3DDevice9* device;
		UINT first = 0, n = 0;
		float values[LinearPreDecode::Last + 1][4];
		explicit PreDecodeRun(IDirect3DDevice9* d) : device(d) {}
		~PreDecodeRun() { Flush(); }
		void Flush() { if (n) SendPixel(device, LinearPreDecode::CopyBase + first, &values[0][0], n); n = 0; }
		void Add(UINT r, const float* v) {
			using namespace LinearPreDecode;
			if (CopiesValid && CopyGamma == Gamma && CopySoftenAmbientChroma == SoftenAmbientChroma && SourceKnown[r] && !memcmp(Source[r], v, sizeof(float) * 4)) { Flush(); return; }
			if (n && first + n != r) Flush();
			if (!n) first = r;
			DecodeRegFast(r, values[n], v, Gamma);
			if (LeanHooks::On) KeepDecoded(r, values[n]);	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): kept for PreDecodeRestore
			memcpy(Source[r], v, sizeof(float) * 4);
			SourceKnown[r] = true;
			StatCopies++;
			n++;
		}
	};

	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): c0-c12 for PreDecodeRefresh. While the filter's copy is trusted (Use() would return 1:
	// frame thread, not recording, filter on, no other thread lately) and knows every decoded register, it holds what the device holds (the
	// invariant SkipRedundantConstants already rests on), so it is read instead of the device. Otherwise the device is read as today and,
	// if trusted, its values seed the copy (exact: the device just reported them). DXVK fork only (not yet compared on native D3D9).
	inline bool CopyTrusted(DWORD tid) { return FrameThread(tid) && Enabled && !Broken && !Foreign && ForeignTick == SeenForeignTick; }	// Use() > 0, no side effects
	inline bool SameSource(const float* copy, const float* device) {	// bitwise; a NaN the runtime stored as 0 (or another NaN) counts as the same
		for (int c = 0; c < 4; c++) {
			UInt32 a, b;
			memcpy(&a, copy + c, sizeof(a));
			memcpy(&b, device + c, sizeof(b));
			const bool nanA = (a & 0x7F800000u) == 0x7F800000u && (a & 0x007FFFFFu), nanB = (b & 0x7F800000u) == 0x7F800000u && (b & 0x007FFFFFu);
			if (a != b && !(nanA && (b == 0 || nanB))) return false;
		}
		return true;
	}
	__declspec(noinline) inline bool PreDecodeReadLean(IDirect3DDevice9* self, float* game) {
		using namespace LinearPreDecode;
		const DWORD tid = Tid();
		const bool fork = DxvkCompute::HasExtension();
		bool fromCopy = fork && CopyTrusted(tid);
		for (UINT r = 1; fromCopy && r <= Last; r++) if (Decodes(r) && !Pixel.known[r]) fromCopy = false;
		if (fromCopy) {
			memcpy(game, Pixel.value, sizeof(float) * 4 * (Last + 1));
			if (GpuTimer::Enabled) StatCopyHits++;	// (cross-review m1: counted on F10 frames only, as the other lean counters)
			if (GpuTimer::Enabled && (++LeanTickCopy & 63) == 0) {	// F10 self-check, 1 refresh in 64: the device must hold the copy's values
				float device[(Last + 1) * 4];
				if (SUCCEEDED(self->GetPixelShaderConstantF(0, device, Last + 1))) {
					StatCopyChecks++;
					for (UINT r = 1; r <= Last; r++) if (Decodes(r) && !SameSource(game + r * 4, device + r * 4)) { StatCopyMismatches++; break; }
					memcpy(game, device, sizeof(device));	// (this sample then decodes what today's read gives)
				}
			}
			return true;
		}
		if (FAILED(self->GetPixelShaderConstantF(0, game, Last + 1))) { StatReadFailures++; Tracked = false; return false; }
		if (GpuTimer::Enabled) StatCopyMisses++;
		// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): the seed lets the filter drop c0-c12 re-sends today passes through (the device holds those
		// values, so its state is the same; F10 pixel "skipped" may rise: judge by the self-checks, not skip counts). BeginFrame forgets it at a flip off.
		if (fork && CopyTrusted(tid)) {
			memcpy(Pixel.value, game, sizeof(float) * 4 * (Last + 1));
			for (UINT r = 0; r <= Last; r++) Pixel.known[r] = true;
			if (GpuTimer::Enabled) StatCopySeeds++;
		}
		return true;
	}

	// A LIN_PREDECODED shader is now bound: read the game's c1-c12 back from the device (the runtime's own copy, so it is the
	// truth whatever wrote them: the game, a state block, anyone) and remake every copy that does not match.
	__declspec(noinline) inline void PreDecodeRefresh(IDirect3DDevice9* self) {
		using namespace LinearPreDecode;
		float game[(Last + 1) * 4];
		if (LeanHooks::On) { if (!PreDecodeReadLean(self, game)) return; }	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): see PreDecodeReadLean
		else if (FAILED(self->GetPixelShaderConstantF(0, game, Last + 1))) { StatReadFailures++; return; }
		if (!CopiesValid || CopyGamma != Gamma || CopySoftenAmbientChroma != SoftenAmbientChroma) for (UINT r = 0; r <= Last; r++) SourceKnown[r] = false;
		CopiesValid = true;	// (before the copies: PreDecodeCopy compares against the sources only while valid)
		CopyGamma = Gamma;
		CopySoftenAmbientChroma = SoftenAmbientChroma;
		if (UseCache) {	// UNOFFICIAL 2026-10-21 PreDecodeCache
			PreDecodeRun run(self);
			for (UINT r = 1; r <= Last; r++) { if (Decodes(r)) run.Add(r, game + r * 4); else run.Flush(); }
		}
		else for (UINT r = 1; r <= Last; r++) if (Decodes(r)) PreDecodeCopy(self, r, game + r * 4);
		StatRefreshes++;
		if (LeanHooks::On) Tracked = true;	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): Source now equals the device's c1, c3-c12
	}

	// After a state block or a reset: the bound shader may have changed, the copies may be stale.
	__declspec(noinline) inline void PreDecodeResync(IDirect3DDevice9* device) {
		if (LeanHooks::On) LinearPreDecode::Tracked = false;	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): until the refresh below
		LinearPreDecode::CopiesValid = false;
		LinearPreDecode::Active = false;
		IDirect3DPixelShader9* shader = nullptr;
		if (device && SUCCEEDED(device->GetPixelShader(&shader)) && shader) {
			LinearPreDecode::Active = LinearPreDecode::Is(shader);
			shader->Release();
		}
		if (LinearPreDecode::Active) PreDecodeRefresh(device);
	}

	// UNOFFICIAL 2026-10-27 (P83 crash on native Windows D3D9, switching weapons indoors: an access violation in d3d9.dll, stack
	// EffectRecord::Render -> the effect's state block Apply -> HookApply -> PreDecodeResync -> SendPixel; DXVK tolerates it): after
	// a state block (Apply, EndStateBlock) or a Reset the copies are only marked stale; the shader and constants are read back and
	// the copies remade at the next constant or shader call on the frame thread (DeferredResync), outside the runtime's own call.
	// Every draw is preceded by one of those calls, so no lit draw sees stale copies.
	inline bool ResyncPending = false;
	inline void DeferResync() {
		if (LeanHooks::On) LinearPreDecode::Tracked = false;	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): c1-c12 may have changed unseen
		if (LinearPreDecode::Shaders.empty()) return;
		LinearPreDecode::CopiesValid = false;
		ResyncPending = true;
	}
	inline void DeferredResync(IDirect3DDevice9* self) {
		if (!ResyncPending || !PreDecodeThread()) return;
		ResyncPending = false;
		PreDecodeResync(self);
	}

	// UNOFFICIAL 2026-10-27 ManyLampsOnePass (ManyLamps.h AfterPixelWrite): called after every pixel-constant upload made through this body,
	// so a block NVR keeps in some registers can be put back when something else wrote over it. Null unless set (Render.cpp).
	inline void (*PixelWriteAfter)(UINT start, UINT count) = nullptr;

	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): the uploads PreDecodeRefresh makes after a write above c12 hit c64-c75 (the game's
	// per-draw zero write over c39-c86), without its read-back and re-decode. Exact under the guard: c1-c12 are unchanged since the last
	// refresh (Tracked: every write since went through HookPixel's tracking, no state block / reset / other thread / shader-set change), so
	// the refresh would read back Source, forget it, decode it again to Decoded (same bits: DecodeFast is deterministic, same gamma) and
	// send [c64] then [c66..c75] through SendPixel (PreDecodeCache's two runs); this makes those two calls with those bytes and leaves
	// CopiesValid, CopyGamma, Source and SourceKnown as the refresh does. PreDecodeCache off: the refresh's eleven uploads instead.
	inline bool CanRestore() {
		using namespace LinearPreDecode;
		if (!UseCache || CopyGamma != Gamma || CopySoftenAmbientChroma != SoftenAmbientChroma || !Tracked || Foreign || ForeignTick != SeenForeignTick) return false;
		for (UINT r = 1; r <= Last; r++) if (Decodes(r) && (!SourceKnown[r] || DecodedGamma[r] != Gamma || DecodedSoftenAmbientChroma[r] != SoftenAmbientChroma)) return false;
		return true;
	}
	__declspec(noinline) inline void PreDecodeRestore(IDirect3DDevice9* self) {
		using namespace LinearPreDecode;
		CopiesValid = true;
		CopyGamma = Gamma;
		CopySoftenAmbientChroma = SoftenAmbientChroma;
		SendPixel(self, CopyBase + 1, &Decoded[1][0], 1);
		SendPixel(self, CopyBase + 3, &Decoded[3][0], Last - 2);
		if (GpuTimer::Enabled) StatRestores++;
		if (GpuTimer::Enabled && (++LeanTickRestore & 31) == 0) {	// F10 self-check, 1 restore in 32: the device's c1, c3-c12 must equal Source
			float game[(Last + 1) * 4];
			if (SUCCEEDED(self->GetPixelShaderConstantF(0, game, Last + 1))) {
				StatRestoreChecks++;
				for (UINT r = 1; r <= Last; r++) if (Decodes(r) && !SameSource(Source[r], game + r * 4)) { StatRestoreMismatches++; break; }
			}
		}
	}
	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): HookPixel's LinearPreDecode branch moved out of line (it holds a PreDecodeRun, whose
	// array and destructor gave every HookPixel call an EH frame and a /GS cookie), the same three branches, with the restore in place of the
	// refresh when CanRestore.
	__declspec(noinline) inline void PreDecodeAfterWrite(IDirect3DDevice9* self, UINT start, const float* data, UINT count, bool wasValid) {
		if (!LinearPreDecode::CopiesValid) {
			if (wasValid && start > LinearPreDecode::Last && CanRestore()) PreDecodeRestore(self);
			else PreDecodeRefresh(self);	// (reads back what this call just set too)
		}
		else if (start <= LinearPreDecode::Last && LinearPreDecode::UseCache) {	// UNOFFICIAL 2026-10-21 PreDecodeCache
			PreDecodeRun run(self);
			for (UINT i = 0; i < count && start + i <= LinearPreDecode::Last; i++) {
				if (LinearPreDecode::Decodes(start + i)) run.Add(start + i, data + i * 4);
				else run.Flush();
			}
		}
		else if (start <= LinearPreDecode::Last)
			for (UINT i = 0; i < count && start + i <= LinearPreDecode::Last; i++)
				if (LinearPreDecode::Decodes(start + i)) PreDecodeCopy(self, start + i, data + i * 4);
	}

	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): today's HookPixel (LeanHooks off), unchanged.
	__declspec(noinline) inline HRESULT STDMETHODCALLTYPE HookPixelToday(IDirect3DDevice9* self, UINT start, const float* data, UINT count) {
		DeferredResync(self);
		const HRESULT result = SendPixel(self, start, data, count);
		// (2026-11-11: not inside one of NVR's own effect draws, SharedDrawState::OwnPass: those uploads are the effect's own constants,
		// and putting the lamp block "back" over them blackened Reflections' D3D9 composite in RenderScale rect frames)
		if (PixelWriteAfter && SharedDrawState::OwnPassDepth == 0) PixelWriteAfter(start, count);
		// UNOFFICIAL LinearPreDecode: while a LIN_PREDECODED shader is bound, the game's new values of c1 and c3-c12 get their
		// decoded copies at once. A write into c64-c75 by anything else makes the copies stale (remade at the next bind).
		if (data && count && !LinearPreDecode::Shaders.empty() && PreDecodeThread()) {
			if (start <= LinearPreDecode::CopyLast && start + count > LinearPreDecode::CopyFirst) LinearPreDecode::CopiesValid = false;
			// fixes-b #39: stale copies are remade AT ONCE while such a shader is bound (a write into c64-c75 alone used to only flag
			// them, and the draws that followed used the overwritten values until the next shader bind).
			if (LinearPreDecode::Active) {
				if (!LinearPreDecode::CopiesValid) PreDecodeRefresh(self);	// (reads back what this call just set too)
				else if (start <= LinearPreDecode::Last && LinearPreDecode::UseCache) {	// UNOFFICIAL 2026-10-21 PreDecodeCache
					PreDecodeRun run(self);
					for (UINT i = 0; i < count && start + i <= LinearPreDecode::Last; i++) {
						if (LinearPreDecode::Decodes(start + i)) run.Add(start + i, data + i * 4);
						else run.Flush();
					}
				}
				else if (start <= LinearPreDecode::Last)
					for (UINT i = 0; i < count && start + i <= LinearPreDecode::Last; i++)
						if (LinearPreDecode::Decodes(start + i)) PreDecodeCopy(self, start + i, data + i * 4);
			}
		}
		return result;
	}

	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): today's body with one TEB thread id for the call (a call cannot change thread;
	// Recording and Thread are re-read at each of today's tests), the filter inlined, the LinearPreDecode branch out of line (so no EH
	// frame or /GS cookie here) and the restore in it. The same device calls with the same arguments in the same order.
	__declspec(noinline) inline HRESULT STDMETHODCALLTYPE HookPixelLean(IDirect3DDevice9* self, UINT start, const float* data, UINT count) {
		const DWORD tid = Tid();
		if (ResyncPending && FrameThread(tid)) { ResyncPending = false; PreDecodeResync(self); }	// = DeferredResync
		const HRESULT result = SendPixelLean(self, start, data, count, tid);
		if (PixelWriteAfter && SharedDrawState::OwnPassDepth == 0) PixelWriteAfter(start, count);
		bool tracked = false;
		if (data && count && !LinearPreDecode::Shaders.empty() && FrameThread(tid)) {
			const bool wasValid = LinearPreDecode::CopiesValid;
			if (start <= LinearPreDecode::CopyLast && start + count > LinearPreDecode::CopyFirst) LinearPreDecode::CopiesValid = false;
			if (LinearPreDecode::Active) {
				tracked = true;
				if (!LinearPreDecode::CopiesValid || start <= LinearPreDecode::Last) PreDecodeAfterWrite(self, start, data, count, wasValid);
			}
		}
		// A write into c0-c12 the branch above did not follow (no such shader bound or registered, another thread, recording): the device's
		// c1-c12 may now differ from Source, so no restore before the next refresh.
		if (!tracked && start <= LinearPreDecode::Last) LinearPreDecode::Tracked = false;
		return result;
	}

	inline HRESULT STDMETHODCALLTYPE HookPixel(IDirect3DDevice9* self, UINT start, const float* data, UINT count) {
		if (!LeanHooks::On) return HookPixelToday(self, start, data, count);
		return HookPixelLean(self, start, data, count);	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x)
	}

	// F10 self-check (only while the GPU profile runs): when a LIN_PREDECODED shader is about to be replaced, its draws are done:
	// every copy in c64-c75 must equal the decode of the game's register it stands for, as the device holds both now.
	// (2026-11-30 LeanHooks: out of line, so its 1.2 KB array gives no SetPixelShader call a /GS cookie.)
	__declspec(noinline) inline void PreDecodeCheck(IDirect3DDevice9* self) {
		using namespace LinearPreDecode;
		float game[(CopyLast + 1) * 4];
		if (FAILED(self->GetPixelShaderConstantF(0, game, CopyLast + 1))) { StatReadFailures++; return; }
		StatChecks++;
		for (UINT r = 1; r <= Last; r++) {
			if (!Decodes(r)) continue;
			float d[4];
			DecodeReg(r, d, game + r * 4, Gamma);
			if (memcmp(d, game + (CopyBase + r) * 4, sizeof(d))) { StatMismatches++; break; }
		}
	}

	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): today's HookSetPixelShader (LeanHooks off), unchanged.
	__declspec(noinline) inline HRESULT STDMETHODCALLTYPE HookSetPixelShaderToday(IDirect3DDevice9* self, IDirect3DPixelShader9* shader) {
		if (GpuTimer::Enabled && LinearPreDecode::Active && !LinearPreDecode::Shaders.empty() && PreDecodeThread()) PreDecodeCheck(self);
		const HRESULT result = OrigSetPixelShader(self, shader);
		if (SUCCEEDED(result) && PixelShaderObserver) PixelShaderObserver(shader);
		if (SUCCEEDED(result) && !LinearPreDecode::Shaders.empty() && PreDecodeThread()) {
			ResyncPending = false;	// (2026-10-27) this bind decides Active and refreshes the copies itself
			LinearPreDecode::Active = LinearPreDecode::Is(shader);
			if (LinearPreDecode::Active) PreDecodeRefresh(self);
		}
		return result;
	}

	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): the same body with one TEB thread id for both thread tests (Recording and Thread
	// re-read at each): the same branches and device calls.
	__declspec(noinline) inline HRESULT STDMETHODCALLTYPE HookSetPixelShaderLean(IDirect3DDevice9* self, IDirect3DPixelShader9* shader) {
		const DWORD tid = Tid();
		if (GpuTimer::Enabled && LinearPreDecode::Active && !LinearPreDecode::Shaders.empty() && FrameThread(tid)) PreDecodeCheck(self);
		const HRESULT result = OrigSetPixelShader(self, shader);
		if (SUCCEEDED(result) && PixelShaderObserver) PixelShaderObserver(shader);
		if (SUCCEEDED(result) && !LinearPreDecode::Shaders.empty() && FrameThread(tid)) {
			ResyncPending = false;	// (2026-10-27) this bind decides Active and refreshes the copies itself
			LinearPreDecode::Active = LinearPreDecode::Is(shader);
			if (LinearPreDecode::Active) PreDecodeRefresh(self);
		}
		return result;
	}

	inline HRESULT STDMETHODCALLTYPE HookSetPixelShader(IDirect3DDevice9* self, IDirect3DPixelShader9* shader) {
		if (!LeanHooks::On) return HookSetPixelShaderToday(self, shader);
		return HookSetPixelShaderLean(self, shader);	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x)
	}

	inline HRESULT STDMETHODCALLTYPE HookReset(IDirect3DDevice9* self, D3DPRESENT_PARAMETERS* parameters) {
		if (LeanHooks::On) SharedDrawState::StateEpochBump();	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x perframe): bookkeeping only (DrawState.h StateEpoch)
		if (BeforeResetObserver) BeforeResetObserver();
		if (GetCurrentThreadId() != Thread) {
			InterlockedIncrement(&ForeignTick);
			const HRESULT r = OrigReset(self, parameters);
			if (StateLostObserver) StateLostObserver();
			if (AfterResetObserver) AfterResetObserver(SUCCEEDED(r));
			if (LeanHooks::On) SharedDrawState::StateEpochBump();
			return r;
		}
		Wipe();
		const HRESULT result = OrigReset(self, parameters);
		if (StateLostObserver) StateLostObserver();
		Wipe();
		DeferResync();	// UNOFFICIAL LinearPreDecode (2026-10-27: at the next constant or shader call, see DeferResync)
		if (AfterResetObserver) AfterResetObserver(SUCCEEDED(result));
		if (LeanHooks::On) SharedDrawState::StateEpochBump();	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x perframe)
		return result;
	}

	inline HRESULT STDMETHODCALLTYPE HookBeginStateBlock(IDirect3DDevice9* self) {
		const HRESULT result = OrigBeginStateBlock(self);
		if (SUCCEEDED(result)) Recording = true;
		// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x perframe): bookkeeping only (DrawState.h StateEpoch): Set calls from here on are recorded
		if (LeanHooks::On) { if (SUCCEEDED(result)) SharedDrawState::StateRecording = true; SharedDrawState::StateEpochBump(); }
		return result;
	}

	inline HRESULT STDMETHODCALLTYPE HookEndStateBlock(IDirect3DDevice9* self, IDirect3DStateBlock9** block) {
		Recording = false;
		if (LeanHooks::On) { SharedDrawState::StateRecording = false; SharedDrawState::StateEpochBump(); }	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x perframe)
		if (GetCurrentThreadId() == Thread) Wipe();	// in case the runtime applied what it recorded
		else InterlockedIncrement(&ForeignTick);
		const HRESULT result = OrigEndStateBlock(self, block);
		if (StateLostObserver) StateLostObserver();
		if (GetCurrentThreadId() == Thread) DeferResync();	// UNOFFICIAL LinearPreDecode (2026-10-27: deferred, see DeferResync)
		if (LeanHooks::On) SharedDrawState::StateEpochBump();	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x perframe)
		return result;
	}

	inline HRESULT STDMETHODCALLTYPE HookApply(IDirect3DStateBlock9* self) {
		if (SharedDrawState::IsNoShaderStateBlock(self)) {
			if (LeanHooks::On) SharedDrawState::StateEpochBump();
			const HRESULT result = OrigApply(self);
			if (LeanHooks::On) SharedDrawState::StateEpochBump();
			return result;
		}
		if (LeanHooks::On) SharedDrawState::StateEpochBump();	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x perframe): bookkeeping only (DrawState.h StateEpoch)
		if (GetCurrentThreadId() == Thread) Wipe();	// it may set any constant without going through the calls above
		else InterlockedIncrement(&ForeignTick);
		const HRESULT result = OrigApply(self);
		if (StateLostObserver) StateLostObserver();
		// UNOFFICIAL LinearPreDecode: it may also have set the pixel shader. 2026-10-27: no device calls in here any more (the native
		// D3D9 crash): the copies are remade at the next constant or shader call (DeferResync).
		if (GetCurrentThreadId() == Thread) DeferResync();
		if (LeanHooks::On) SharedDrawState::StateEpochBump();	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x perframe): the Apply's changes are in
		return result;
	}

	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x perframe review): HookApply's bookkeeping without the Apply, for the settings menu's skipped
	// round trip (ImGuiManager.cpp, whose last call is its state block's Apply): exact, the filter, predecode and ShaderWarmUp2 state end as there.
	inline void LeanApplySkipped() {
		if (!Hooked) return;	// (Apply not detoured: today's Apply did none of this either)
		SharedDrawState::StateEpochBump();
		if (GetCurrentThreadId() == Thread) Wipe();
		else InterlockedIncrement(&ForeignTick);
		if (StateLostObserver) StateLostObserver();
		if (GetCurrentThreadId() == Thread) DeferResync();
	}

	// Once, with the device (Render.cpp, at the start of a frame). Detours the bodies the device's vtable points at now.
	inline void Install(IDirect3DDevice9* device) {
		if (Installed || !device) return;
		Installed = true;
		void** vtable = *(void***)device;
		OrigReset = (ResetFn)vtable[16];
		OrigBeginStateBlock = (DeviceFn)vtable[60];
		OrigEndStateBlock = (EndStateBlockFn)vtable[61];
		OrigVertex = (SetConstantsFn)vtable[94];
		OrigPixel = (SetConstantsFn)vtable[109];
		OrigSetPixelShader = (SetPixelShaderFn)vtable[107];	// UNOFFICIAL LinearPreDecode
		IDirect3DStateBlock9* block = nullptr;
		if (SUCCEEDED(device->CreateStateBlock(D3DSBT_PIXELSTATE, &block)) && block) {
			OrigApply = (ApplyFn)(*(void***)block)[5];
			block->Release();
		}
		if (!OrigApply) {
			Logger::Log("UNOFFICIAL SkipRedundantConstants: no state block to hook; filter not installed.");
			if (!LinearPreDecode::Shaders.empty()) Logger::Log("ERROR: LinearPreDecode needs the constant hooks: lit objects' light colours will be wrong; set [Shaders.PBR.Linear] PreDecode = false.");
			return;
		}
		DetourTransactionBegin();
		DetourUpdateThread(GetCurrentThread());
		DetourAttach(&(PVOID&)OrigReset, (PVOID)&HookReset);
		DetourAttach(&(PVOID&)OrigBeginStateBlock, (PVOID)&HookBeginStateBlock);
		DetourAttach(&(PVOID&)OrigEndStateBlock, (PVOID)&HookEndStateBlock);
		DetourAttach(&(PVOID&)OrigApply, (PVOID)&HookApply);
		DetourAttach(&(PVOID&)OrigVertex, (PVOID)&HookVertex);
		DetourAttach(&(PVOID&)OrigPixel, (PVOID)&HookPixel);
		DetourAttach(&(PVOID&)OrigSetPixelShader, (PVOID)&HookSetPixelShader);
		const LONG result = DetourTransactionCommit();
		if (result != NO_ERROR) {
			Broken = true;
			Logger::Log("UNOFFICIAL SkipRedundantConstants: detours failed (%ld); filter off.", result);
			if (!LinearPreDecode::Shaders.empty()) Logger::Log("ERROR: LinearPreDecode needs the constant hooks: lit objects' light colours will be wrong; set [Shaders.PBR.Linear] PreDecode = false.");
			return;
		}
		Hooked = true;
		SharedDrawState::StateEpochHooked = true;	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x perframe): the four hooks above move StateEpoch
		Wipe();
		Logger::Log("UNOFFICIAL SkipRedundantConstants: shader-constant uploads the device already holds are skipped (setting %s).",
			TheSettingManager->GetSettingI("Main.Main.Performance", "SkipRedundantConstants") ? "on" : "off");
	}

	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): the lean paths' F10 line (its own line, printed only while LeanHooks is on, so the two
	// lines above read the same as before), and its counters' reset.
	inline void LeanStatsReset() {
		StatLeanChecks = StatLeanMismatches = StatRestores = StatRestoreChecks = StatRestoreMismatches = 0;
		StatCopyHits = StatCopyMisses = StatCopySeeds = StatCopyChecks = StatCopyMismatches = 0;
	}
	inline void LeanLog(double perFrame) {
		Logger::Log("LEAN HOOKS constant filter: thread id from the TEB %s | filter self-check: %u of %u sampled calls differed | predecode: %.1f restores per frame (self-check: %u of %u sampled differed) | refresh reads %.1f from the filter's copy, %.1f from the device (%.1f seeded) per frame (self-check: %u of %u sampled differed)",
			TidOk ? "yes" : "NO (GetCurrentThreadId)", StatLeanMismatches, StatLeanChecks, StatRestores * perFrame, StatRestoreMismatches, StatRestoreChecks,
			StatCopyHits * perFrame, StatCopyMisses * perFrame, StatCopySeeds * perFrame, StatCopyMismatches, StatCopyChecks);
		LeanStatsReset();
	}

	// Each frame: the setting (live; turning it on starts from an empty copy), and the F10 line.
	inline void BeginFrame(IDirect3DDevice9* device) {
		Thread = GetCurrentThreadId();
		// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): the TEB thread id checked against the import once a frame (Tid() falls back if
		// they differ). Just switched on: the next refresh remakes every copy (as a gamma change does), which fills Decoded[], and the
		// restore waits for it (Tracked and Decoded are not kept while LeanHooks is off).
		if (LeanHooks::On) {
			TidOk = __readfsdword(0x24) == Thread;
			if (LeanHooks::Changed) { LinearPreDecode::CopiesValid = false; LinearPreDecode::Tracked = false; LeanStatsReset(); }
		}
		// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x): just switched off: forget c0-c12 in the pixel copy (what PreDecodeReadLean may have seeded),
		// so today's code drops no upload on a known[] only the lean path set. Exact: unknown only lets uploads through; not Wipe(), so StatWipes stays.
		else if (LeanHooks::Changed) for (UINT r = 0; r <= LinearPreDecode::Last; r++) Pixel.known[r] = false;
		Install(device);
		LinearPreDecode::UseCache = TheSettingManager->SettingsMain.Main.PreDecodeCache;	// UNOFFICIAL 2026-10-21 (cpulimits)
		// UNOFFICIAL LinearPreDecode: the gamma changed (live setting): the copies are remade at the next bind of such a shader.
		if (LinearPreDecode::CopyGamma != LinearPreDecode::Gamma || LinearPreDecode::CopySoftenAmbientChroma != LinearPreDecode::SoftenAmbientChroma) LinearPreDecode::CopiesValid = false;
		const bool enabled = TheSettingManager->SettingsMain.Main.SkipRedundantConstants;	// read by SettingManager::LoadSettings, not by name each frame
		if (enabled && !Enabled) Wipe();
		Enabled = enabled;
		// Another thread (the loading screen) set constants: pause until it has been quiet for 30 frames, then start again
		// from an empty copy.
		const LONG foreignTick = ForeignTick;
		if (foreignTick != SeenForeignTick) {
			if (!Foreign) StatPauses++;
			SeenForeignTick = foreignTick;
			Foreign = true;
			QuietFrames = 0;
			// fixes-b #39: another thread (the loading screen) may have written the device's constants, c64-c75 included, without
			// this thread seeing it: re-sync the decoded copies from the device.
			if (!LinearPreDecode::Shaders.empty()) PreDecodeResync(device);
		}
		else if (Foreign && ++QuietFrames >= 30) {
			Foreign = false;
			Wipe();
		}
		if (GpuTimer::Enabled && Installed && ++StatFrames >= 240) {
			const double perFrame = 1.0 / StatFrames;
			Logger::Log("CONSTANT FILTER %s: pixel %.0f calls, %.0f skipped (%.0f%%) | vertex %.0f calls, %.0f skipped (%.0f%%) per frame | copy wiped %.1f times per frame | paused for another thread %u times so far",
				Broken ? "OFF (detours failed)" : !Enabled ? "off" : Foreign ? "paused (another thread)" : "on", StatPixelCalls * perFrame, StatPixelSkipped * perFrame,
				StatPixelCalls > 0 ? 100.0 * StatPixelSkipped / StatPixelCalls : 0.0, StatVertexCalls * perFrame, StatVertexSkipped * perFrame,
				StatVertexCalls > 0 ? 100.0 * StatVertexSkipped / StatVertexCalls : 0.0, StatWipes * perFrame, StatPauses);
			if (!LinearPreDecode::Shaders.empty())	// UNOFFICIAL LinearPreDecode
				Logger::Log("LINEAR PREDECODE: %u shaders, %.0f decoded copies and %.0f copy refreshes per frame (gamma %.2f), %u read-back failures | self-check: %u of %u finished draw runs had a stale copy | PreDecodeCache %s: %.0f channel lookups per frame, %.1f%% from the table",
					(unsigned)LinearPreDecode::Shaders.size(), LinearPreDecode::StatCopies * perFrame, LinearPreDecode::StatRefreshes * perFrame, LinearPreDecode::Gamma,
					LinearPreDecode::StatReadFailures, LinearPreDecode::StatMismatches, LinearPreDecode::StatChecks, LinearPreDecode::UseCache ? "on" : "off",
					LinearPreDecode::StatPowLookups * perFrame, LinearPreDecode::StatPowLookups ? 100.0 * (LinearPreDecode::StatPowLookups - LinearPreDecode::StatPowMisses) / LinearPreDecode::StatPowLookups : 0.0);
			if (LeanHooks::On) LeanLog(perFrame);	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x)
			if (LeanHooks::On) LeanSettingsLog(perFrame);	// UNOFFICIAL 2026-11-30 LeanHooks (engine-cpu-2x settings): SettingManager.cpp
			LinearPreDecode::StatPowLookups = LinearPreDecode::StatPowMisses = 0;
			LinearPreDecode::StatMismatches = LinearPreDecode::StatChecks = 0;
			LinearPreDecode::StatCopies = LinearPreDecode::StatRefreshes = 0;
			StatFrames = 0;
			StatVertexCalls = StatVertexSkipped = StatPixelCalls = StatPixelSkipped = StatWipes = 0;
		}
	}
}
