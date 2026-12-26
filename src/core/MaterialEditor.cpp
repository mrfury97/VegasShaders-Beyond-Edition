#include "MaterialEditor.h"
#include "EyeMesh.h"
#include "DdsTranscode.h"
#include "GpuDrivenWorld.h"
#include "ImGuiManager.h"
#include "MenuWidgets.h"
#include "Paths.h"
#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace MaterialEditor {
namespace {

// ---- Small String & Math Utilities -------------------------------------------------------------------------------------------

std::string ToLower(std::string s) {
	for (char& c : s) c = (char)std::tolower((unsigned char)c);
	return s;
}

uint32_t Fnv1a32(const std::string& s) {
	uint32_t h = 2166136261u;
	for (unsigned char c : s) {
		h ^= c;
		h *= 16777619u;
	}
	return h;
}

std::string FileNameOf(const std::string& path) {
	const size_t sl = path.find_last_of("\\/");
	return sl == std::string::npos ? path : path.substr(sl + 1);
}

bool ContainsNoCase(const char* hay, const char* needle) {
	if (!hay || !needle || !needle[0]) return false;
	const size_t nlen = strlen(needle);
	for (const char* p = hay; *p; ++p) {
		if (_strnicmp(p, needle, nlen) == 0) return true;
	}
	return false;
}

bool FileExists(const std::string& path) {
	const DWORD attr = GetFileAttributesA(path.c_str());
	return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

// Validates that a relative save target stays within Data\textures\ without path traversal or drive prefixes.
bool IsSafeTexturesSubpath(const std::string& relOrDataPath) {
	if (relOrDataPath.empty() || relOrDataPath.find(':') != std::string::npos) return false;
	if (relOrDataPath[0] == '\\' || relOrDataPath[0] == '/') return false;
	std::string norm = relOrDataPath;
	for (char& c : norm) if (c == '/') c = '\\';
	std::string low = ToLower(norm);
	if (low.compare(0, 14, "data\\textures\\") != 0 && low.compare(0, 9, "textures\\") != 0) return false;
	size_t i = 0;
	while (i <= norm.size()) {
		size_t next = norm.find('\\', i);
		if (next == std::string::npos) next = norm.size();
		const size_t len = next - i;
		if ((len == 1 && norm[i] == '.') || (len == 2 && norm[i] == '.' && norm[i + 1] == '.')) return false;
		i = next + 1;
	}
	return true;
}

bool ContainsWhitespace(const std::string& s) {
	for (unsigned char c : s) {
		if (isspace(c)) return true;
	}
	return false;
}

bool WriteBytesAtomic(const std::string& diskPath, const char* data, size_t size) {
	const std::string tmpPath = diskPath + ".tmp";
	{
		std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
		if (!out || (size > 0 && !out.write(data, (std::streamsize)size))) {
			DeleteFileA(tmpPath.c_str());
			return false;
		}
		out.flush();
		if (!out) {
			out.close();
			DeleteFileA(tmpPath.c_str());
			return false;
		}
	}
	if (!MoveFileExA(tmpPath.c_str(), diskPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
		DeleteFileA(tmpPath.c_str());
		return false;
	}
	return true;
}

// Resolves a relative "Data\..." path cleanly against the game root directory when relative.
std::string ResolveGamePath(const std::string& p) {
	if (p.empty()) return p;
	if ((p.size() >= 2 && p[1] == ':') || p[0] == '\\' || p[0] == '/') return p;
	const std::string& root = Paths::GameRoot();
	if (root.empty()) return p;
	return root + "\\" + p;
}

// ---- Target Part & Scene Discovery -------------------------------------------------------------------------------------------

struct TargetPart {
	std::string meshName;
	bool        hasRealMeshName = false;
	std::string normDiffuse;
	std::string rawDiffuse;
	std::string normNormal;
	std::string normEnvMask;
	bool        hasSpecular = true;
	bool        hasEnvMap = false;
	float       envMapScale = 0.0f;
	bool        hasMaterial = false;
	float       glossiness = 20.0f;
	float       specularLuma = 0.5f;
	bool        isEmissive = false;
	bool        isRefraction = false;
	bool        isSkinned = false;
	bool        isFaceGen = false;
	bool        isHair = false;
	bool        isEyeEnv = false;
	bool        isWindowEnv = false;
	bool        isDecal = false;
	IDirect3DTexture9* diffD3D = nullptr;
	IDirect3DTexture9* normD3D = nullptr;
	IDirect3DTexture9* envMaskD3D = nullptr;

	TargetPart() = default;
	~TargetPart() { ReleaseTex(); }
	TargetPart(const TargetPart& o) { CopyFrom(o); }
	TargetPart& operator=(const TargetPart& o) { if (this != &o) { ReleaseTex(); CopyFrom(o); } return *this; }
	TargetPart(TargetPart&& o) noexcept { MoveFrom(o); }
	TargetPart& operator=(TargetPart&& o) noexcept { if (this != &o) { ReleaseTex(); MoveFrom(o); } return *this; }

	void ReleaseTex() {
		if (diffD3D) { diffD3D->Release(); diffD3D = nullptr; }
		if (normD3D) { normD3D->Release(); normD3D = nullptr; }
		if (envMaskD3D) { envMaskD3D->Release(); envMaskD3D = nullptr; }
	}
private:
	void CopyFrom(const TargetPart& o) {
		meshName = o.meshName; hasRealMeshName = o.hasRealMeshName;
		normDiffuse = o.normDiffuse; rawDiffuse = o.rawDiffuse;
		normNormal = o.normNormal; normEnvMask = o.normEnvMask;
		hasSpecular = o.hasSpecular; hasEnvMap = o.hasEnvMap; envMapScale = o.envMapScale;
		hasMaterial = o.hasMaterial; glossiness = o.glossiness; specularLuma = o.specularLuma;
		isEmissive = o.isEmissive; isRefraction = o.isRefraction; isSkinned = o.isSkinned;
		isFaceGen = o.isFaceGen; isHair = o.isHair; isEyeEnv = o.isEyeEnv; isWindowEnv = o.isWindowEnv; isDecal = o.isDecal;
		diffD3D = o.diffD3D; if (diffD3D) diffD3D->AddRef();
		normD3D = o.normD3D; if (normD3D) normD3D->AddRef();
		envMaskD3D = o.envMaskD3D; if (envMaskD3D) envMaskD3D->AddRef();
	}
	void MoveFrom(TargetPart& o) noexcept {
		meshName = std::move(o.meshName); hasRealMeshName = o.hasRealMeshName;
		normDiffuse = std::move(o.normDiffuse); rawDiffuse = std::move(o.rawDiffuse);
		normNormal = std::move(o.normNormal); normEnvMask = std::move(o.normEnvMask);
		hasSpecular = o.hasSpecular; hasEnvMap = o.hasEnvMap; envMapScale = o.envMapScale;
		hasMaterial = o.hasMaterial; glossiness = o.glossiness; specularLuma = o.specularLuma;
		isEmissive = o.isEmissive; isRefraction = o.isRefraction; isSkinned = o.isSkinned;
		isFaceGen = o.isFaceGen; isHair = o.isHair; isEyeEnv = o.isEyeEnv; isWindowEnv = o.isWindowEnv; isDecal = o.isDecal;
		diffD3D = o.diffD3D; o.diffD3D = nullptr;
		normD3D = o.normD3D; o.normD3D = nullptr;
		envMaskD3D = o.envMaskD3D; o.envMaskD3D = nullptr;
	}
};

MaterialRules::MeshSignals BuildSignalsForPart(const TargetPart& part) {
	MaterialRules::MeshSignals sig = {};
	sig.MeshName = part.hasRealMeshName ? part.meshName.c_str() : nullptr;
	sig.IsFaceGen = part.isFaceGen;
	sig.IsHair = part.isHair;
	sig.IsEyeEnv = part.isEyeEnv;
	sig.IsWindowEnv = part.isWindowEnv;
	sig.IsRefraction = part.isRefraction;
	sig.IsDecal = part.isDecal;
	sig.IsSkinned = part.isSkinned;
	sig.HasEnvMap = part.hasEnvMap;
	sig.HasEnvMask = !part.normEnvMask.empty() || part.envMaskD3D != nullptr;
	sig.EnvMapScale = part.envMapScale;
	sig.HasSpecular = part.hasSpecular;
	sig.HasMaterial = part.hasMaterial;
	sig.Glossiness = part.glossiness;
	sig.SpecularLuma = part.specularLuma;
	sig.IsEmissive = part.isEmissive;
	return sig;
}

struct RmaosParams {
	bool  uniformOverride = false;
	float roughScale = 1.0f;
	float roughBias = 0.0f;
	float roughMin = 0.02f;
	float roughMax = 1.00f;
	float metalScale = 1.0f;
	float metalBias = 0.0f;
	float aoStrength = 1.0f;
	float specF0Scale = 1.0f;
	int   saveFormat = 0; // 0 = DXT5/BC3, 1 = RGBA8 uncompressed
	int   saveRes = 0;    // 0 = Native, 1 = 1024, 2 = 512, 3 = 256
};

struct CpuRgbaImage {
	uint32_t width = 0;
	uint32_t height = 0;
	std::vector<uint8_t> rgba; // RGBA8 interleaved (4 bytes/pixel)
	std::string sourceDesc;
	bool valid() const { return width > 0 && height > 0 && rgba.size() == (size_t)width * height * 4u; }
};

enum class AssignScope : int {
	Texture = 0,     // file <diffuse.dds> <class>
	AllObjectParts = 1, // file lines for every unique texture on picked object
	FolderFinal = 2, // folder <dir>\ <class> final
	MeshTexture = 3  // mesh <meshName> <diffuse.dds> <class>
};

struct PendingRuleWrite {
	enum class Kind { CustomClass, FileRule, MeshRule, FolderRule };
	Kind                kind = Kind::FileRule;
	std::string         meshName;   // raw/normalized mesh name (for MeshRule)
	std::string         path;       // normDiffuse (FileRule/MeshRule) or folder prefix (FolderRule)
	std::string         className;  // target class name (or custom class name for CustomClass)
	MaterialRules::Rule customRule; // only used when kind == CustomClass
};

struct LiveOverrideBackup {
	bool                isMesh = false;
	std::string         normMesh;
	std::string         normPath;
	bool                hadPrev = false;
	MaterialRules::Rule prevRule;
};

struct PaintStroke {
	std::string                     label;
	std::vector<LiveOverrideBackup> liveChanges;
	size_t                          stagedStartIdx = 0;
	size_t                          stagedCount = 0;
};

struct UserRuleEntry {
	int         lineIdx = -1;
	std::string kind;
	std::string target;
	std::string className;
	std::string rawLine;
};

struct HoverInfo {
	bool                                valid = false;
	std::string                         meshName;
	bool                                hasRealMeshName = false;
	std::string                         normDiffuse;
	MaterialEditorBridge::RuleMatchInfo matchInfo;
	bool                                hasRmaos = false;
	float                               hitDist = 0.0f;
};

struct ModalState {
	bool        openRequested = false;
	bool        isRuleSave = false;
	std::string targetPath;
	std::string detailLine;
	bool        hasLooseFileOnDisk = false;
	bool        hasBsaOnly = false;
	std::string pendingNormPath;
	MaterialRules::Rule pendingRule;
	RmaosParams pendingRmaosParams;
};

enum class TargetOrigin { None = 0, EquippedWeapon = 1, ScenePick = 2 };

struct EditorState {
	bool                    useEquippedWeapon = false;
	TargetOrigin            origin = TargetOrigin::None;
	std::string             objectLabel;
	std::vector<TargetPart> parts;
	int                     selectedPartIdx = 0;
	bool                    applyAllParts = false;
	double                  lastWeaponPollMs = 0.0;
	UInt32                  lastWeaponFormId = 0;

	bool                    picking = false;
	bool                    paintMode = false;
	bool                    autoDebugViewOnPaint = true;
	bool                    paintRestoresDebugView = false;
	bool                    debugViewBeforePaint = false;
	int                     pickSkipFrames = 0;
	double                  pickFailMsgUntilMs = 0.0;
	bool                    menuHiddenForPick = false;

	// Paint Mode & Class Assignment state
	std::string             brushClassName = "metal";
	AssignScope             assignScope = AssignScope::Texture;
	AssignScope             paintScope = AssignScope::Texture;
	char                    classFilter[64] = {};
	char                    customClassName[64] = {};
	char                    userRuleFilter[64] = {};
	char                    exportOverrideName[64] = "MyMod_Materials";
	std::unordered_map<std::string, MaterialRules::Rule> liveTexMap;
	std::unordered_map<std::string, MaterialRules::Rule> liveMeshMap;
	std::vector<PendingRuleWrite> stagedWrites;
	std::vector<PaintStroke>      paintUndo;
	bool                    prevKeyV = false;
	bool                    prevKeyZ = false;
	bool                    prevKeyEsc = false;

	// Cached Debug Legend & Class List (rebuilt only when MaterialRevision changes)
	struct LegendEntry { std::string label; ImU32 color; };
	uint32_t                          legendRevision = 0u;
	std::vector<LegendEntry>          legendItems;
	uint32_t                          classesRevision = 0u;
	std::vector<MaterialRules::Rule>  cachedClasses;

	// Throttled hover inspector (zero work when cursor & camera are stationary)
	double                  lastHoverMs = 0.0;
	float                   lastHoverMouseX = -1.0f;
	float                   lastHoverMouseY = -1.0f;
	NiPoint3                lastHoverCamPos = {};
	NiPoint3                lastHoverCamFwd = {};
	uint32_t                lastHoverRev = 0u;
	const void*             lastHoverGeo = nullptr;
	HoverInfo               hover;

	// Managed user rules & loaded override files caches
	std::vector<UserRuleEntry> userRules;
	bool                       userRulesLoaded = false;
	uint32_t                   overrideFilesRevision = 0u;
	std::vector<MaterialEditorBridge::LoadedOverrideFile> loadedOverrideFiles;

	bool                    detachedWindow = false;
	int                     editorTab = 0; // 0 = _rmaos.dds Map Tuner, 1 = Material Rules
	bool                    requestSelectRmaosTab = false;

	// Mode A (MaterialRules) live state for current selected part
	MaterialRules::Rule                 editRule;
	MaterialEditorBridge::RuleMatchInfo matchInfo;
	bool                                ruleIsFile = false;
	bool                                ruleHasOverride = false;
	bool                                ruleLivePreview = true;
	bool                                ruleDirty = false;
	std::unordered_set<std::string>     liveRulePaths;

	// Mode B (_rmaos.dds) live state for current selected part
	MaterialEditorBridge::RmaosStatus rmaosStatus;
	RmaosParams             rmaosParams;
	bool                    rmaosPreviewActive = false;
	std::string             loadedRmaosPath;
	std::string             loadedPartKey;
	CpuRgbaImage            baseFull;
	CpuRgbaImage            basePreview; // max 256x256 for zero-lag live dragging
	struct PreviewGpuEntry {
		IDirect3DTexture9* tex = nullptr;
		uint32_t           w = 0;
		uint32_t           h = 0;
	};
	std::unordered_map<std::string, PreviewGpuEntry> previewGpuByPath;
	std::unordered_set<std::string> livePreviewPaths;

	// Blit helpers for D3DPOOL_DEFAULT / AssetBank stub readback
	IDirect3DPixelShader9*  copyPs = nullptr;
	IDirect3DStateBlock9*   copyStateBlock = nullptr;

	// Feedback & confirmation modal
	std::string             statusMsg;
	bool                    statusIsError = false;
	double                  statusUntilMs = 0.0;
	ModalState              modal;
};

static EditorState S;

double NowMs() {
	static LARGE_INTEGER freq = {};
	if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
	LARGE_INTEGER now = {};
	QueryPerformanceCounter(&now);
	return 1000.0 * (double)now.QuadPart / (double)freq.QuadPart;
}

void SetStatus(const std::string& msg, bool isError = false, double durationMs = 6000.0) {
	S.statusMsg = msg;
	S.statusIsError = isError;
	S.statusUntilMs = NowMs() + durationMs;
}

bool IsBodyOrHandTexture(const std::string& normPath) {
	return normPath.find("\\characters\\") != std::string::npos ||
	       normPath.find("\\pipboy") != std::string::npos ||
	       normPath.find("pipboy") != std::string::npos;
}

IDirect3DTexture9* LiveD3DOf(const NiSourceTexture* st);

bool ExtractPartFromGeometry(NiGeometry* g, TargetPart& out) {
	if (!g || (g->m_flags & NiAVObject::NiFlags::APP_CULLED)) return false;
	BSShaderProperty* prop = (BSShaderProperty*)g->GetProperty(NiProperty::PropertyType::kType_Shade);
	if (!prop) return false;
	const UInt32 vtable = *(UInt32*)prop;
	if (vtable != 0x10AE0D0 && vtable != 0x10B9910) return false;
	if (prop->ulFlags[0] & BSShaderProperty::Landscape) return false;
	BSShaderPPLightingProperty* lighting = (BSShaderPPLightingProperty*)prop;
	NiSourceTexture* diff = lighting->ppTextures[0] ? lighting->ppTextures[0][0] : nullptr;
	if (!diff || !diff->ddsPath1 || !diff->ddsPath1[0]) return false;

	out.ReleaseTex();
	out.normDiffuse = MaterialRules::Normalize(diff->ddsPath1);
	if (out.normDiffuse.empty()) return false;
	out.rawDiffuse = diff->ddsPath1;
	out.hasRealMeshName = (g->m_pcName && g->m_pcName[0]);
	out.meshName = out.hasRealMeshName ? g->m_pcName : FileNameOf(out.normDiffuse);
	out.diffD3D = LiveD3DOf(diff);
	if (out.diffD3D) out.diffD3D->AddRef();
	NiSourceTexture* norm = (lighting->ppTextures[1] && lighting->ppTextures[1][0]) ? lighting->ppTextures[1][0] : nullptr;
	NiSourceTexture* mask = (lighting->ppTextures[5] && lighting->ppTextures[5][0]) ? lighting->ppTextures[5][0] : nullptr;
	out.normD3D = LiveD3DOf(norm);
	if (out.normD3D) out.normD3D->AddRef();
	out.envMaskD3D = LiveD3DOf(mask);
	if (out.envMaskD3D) out.envMaskD3D->AddRef();
	if (norm && norm->ddsPath1) out.normNormal = MaterialRules::Normalize(norm->ddsPath1);
	if (mask && mask->ddsPath1) out.normEnvMask = MaterialRules::Normalize(mask->ddsPath1);
	const UInt32 fl = EyeMesh::Flags(prop);
	out.isFaceGen = (fl & (1u << BSSP_FACEGEN)) != 0;
	out.isHair = (fl & (1u << BSSP_HAIR)) != 0;
	out.isEyeEnv = (fl & (1u << BSSP_EYE_ENVIRONMENT_MAPPING)) != 0;
	out.isWindowEnv = (fl & (1u << BSSP_WINDOW_ENVIRONMENT_MAPPING)) != 0;
	out.isRefraction = (fl & (1u << BSSP_REFRACTION)) != 0;
	out.isDecal = (fl & ((1u << BSSP_DECAL) | (1u << BSSP_DYNAMIC_DECAL))) != 0;
	out.isSkinned = (fl & 0x2u) != 0 || g->skinInstance != nullptr;
	out.hasSpecular = (fl & BSShaderProperty::Specular) != 0;
	out.hasEnvMap = (fl & (1u << BSSP_ENVIRONMENT_MAPPING)) != 0 &&
	                !out.isFaceGen && !out.isHair && !out.isEyeEnv && !out.isWindowEnv;
	out.envMapScale = out.hasEnvMap ? std::clamp(prop->fEnvMapScale, 0.0f, 4.0f) : 0.0f;
	out.hasMaterial = false;
	out.glossiness = 20.0f;
	out.specularLuma = out.hasSpecular ? 0.5f : 0.0f;
	out.isEmissive = false;
	if (const NiMaterialProperty* mat = (const NiMaterialProperty*)g->GetProperty(NiProperty::PropertyType::kType_Material)) {
		out.hasMaterial = true;
		out.glossiness = mat->fShine;
		out.specularLuma = 0.2126f * mat->spec.r + 0.7152f * mat->spec.g + 0.7152f * mat->spec.b;
		const float emitLuma = (0.2126f * mat->emit.r + 0.7152f * mat->emit.g + 0.7152f * mat->emit.b) * mat->fEmitMult;
		out.isEmissive = emitLuma > 0.25f;
	}
	return true;
}

void CollectPartsRecursive(NiAVObject* obj, bool skipBodyHands, std::unordered_set<const void*>& visited,
                           std::unordered_set<std::string>& seenKeys, std::vector<TargetPart>& out, int depth) {
	if (!obj || depth > 48 || !visited.insert(obj).second) return;
	if (obj->m_flags & NiAVObject::NiFlags::APP_CULLED) return;

	if (obj->IsGeometry()) {
		TargetPart part;
		if (ExtractPartFromGeometry((NiGeometry*)obj, part)) {
			const std::string key = MaterialRules::MakeMeshKey(
				part.hasRealMeshName ? MaterialRules::NormalizeMeshName(part.meshName.c_str()) : std::string(),
				part.normDiffuse);
			if ((!skipBodyHands || !IsBodyOrHandTexture(part.normDiffuse)) && seenKeys.insert(key).second)
				out.push_back(std::move(part));
		}
		return;
	}

	if (NiNode* node = obj->IsNiNode()) {
		if (node->IsKindOf(NiSwitchNode::ms_RTTI)) {
			const NiSwitchNode* sw = (const NiSwitchNode*)node;
			if (sw->m_iIndex >= 0 && sw->m_iIndex < (SInt32)node->m_children.end && node->m_children.data)
				CollectPartsRecursive(node->m_children.data[sw->m_iIndex], skipBodyHands, visited, seenKeys, out, depth + 1);
			return;
		}
		if (node->m_children.data && node->m_children.end > 0) {
			const UInt16 n = node->m_children.end;
			for (UInt16 i = 0; i < n; ++i)
				CollectPartsRecursive(node->m_children.data[i], skipBodyHands, visited, seenKeys, out, depth + 1);
		}
	}
}

void CollectPartsFromRoot(NiAVObject* root, bool skipBodyHands, std::vector<TargetPart>& out) {
	out.clear();
	if (!root) return;
	std::unordered_set<const void*> visited;
	std::unordered_set<std::string> seenPaths;
	CollectPartsRecursive(root, skipBodyHands, visited, seenPaths, out, 0);
}

// ---- GPU -> CPU Readback & Base _rmaos Acquisition / Synthesis --------------------------------------------------------------

bool EnsureCopyShader(IDirect3DDevice9* dev) {
	if (!dev) return false;
	if (!S.copyPs) {
		static const char* kCopySrc = "sampler2D s0 : register(s0); float4 main(float2 uv : TEXCOORD0) : COLOR0 { return tex2D(s0, uv); }";
		ID3DXBuffer* code = nullptr;
		ID3DXBuffer* errs = nullptr;
		if (SUCCEEDED(D3DXCompileShader(kCopySrc, (UINT)strlen(kCopySrc), nullptr, nullptr, "main", "ps_3_0", 0, &code, &errs, nullptr)) && code) {
			dev->CreatePixelShader((const DWORD*)code->GetBufferPointer(), &S.copyPs);
		}
		if (errs) errs->Release();
		if (code) code->Release();
	}
	if (!S.copyStateBlock) {
		dev->CreateStateBlock(D3DSBT_ALL, &S.copyStateBlock);
	}
	return S.copyPs != nullptr && S.copyStateBlock != nullptr;
}

bool BlitTextureAndReadback(IDirect3DDevice9* dev, IDirect3DTexture9* srcTex, uint32_t w, uint32_t h, CpuRgbaImage& out) {
	if (!dev || !srcTex || w == 0 || h == 0 || !EnsureCopyShader(dev)) return false;
	w = std::clamp(w, 1u, 2048u);
	h = std::clamp(h, 1u, 2048u);

	IDirect3DTexture9* rtTex = nullptr;
	IDirect3DSurface9* rtSurf = nullptr;
	IDirect3DSurface9* sysSurf = nullptr;
	if (FAILED(dev->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &rtTex, nullptr)) || !rtTex ||
		FAILED(rtTex->GetSurfaceLevel(0, &rtSurf)) || !rtSurf ||
		FAILED(dev->CreateOffscreenPlainSurface(w, h, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &sysSurf, nullptr)) || !sysSurf) {
		if (sysSurf) sysSurf->Release();
		if (rtSurf) rtSurf->Release();
		if (rtTex) rtTex->Release();
		return false;
	}

	IDirect3DSurface9* savedRt[4] = {};
	IDirect3DSurface9* savedDs = nullptr;
	D3DVIEWPORT9 savedVp = {};
	for (DWORD i = 0; i < 4; ++i) dev->GetRenderTarget(i, &savedRt[i]);
	dev->GetDepthStencilSurface(&savedDs);
	dev->GetViewport(&savedVp);
	S.copyStateBlock->Capture();

	bool ok = false;
	if (SUCCEEDED(dev->SetRenderTarget(0, rtSurf))) {
		for (DWORD i = 1; i < 4; ++i) dev->SetRenderTarget(i, nullptr);
		dev->SetDepthStencilSurface(nullptr);
		const D3DVIEWPORT9 vp = { 0, 0, w, h, 0.0f, 1.0f };
		dev->SetViewport(&vp);
		dev->SetRenderState(D3DRS_ZENABLE, FALSE);
		dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
		dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
		dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
		dev->SetRenderState(D3DRS_STENCILENABLE, FALSE);
		dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
		dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
		dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
		dev->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
		dev->SetTexture(0, srcTex);
		dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
		dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
		dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
		dev->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
		dev->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
		dev->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, FALSE);
		dev->SetVertexShader(nullptr);
		dev->SetPixelShader(S.copyPs);
		dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1);
		struct QuadV { float x, y, z, w, u, v; };
		const QuadV q[4] = {
			{ -0.5f,     -0.5f,     0.0f, 1.0f, 0.0f, 0.0f },
			{ (float)w - 0.5f, -0.5f, 0.0f, 1.0f, 1.0f, 0.0f },
			{ -0.5f,     (float)h - 0.5f, 0.0f, 1.0f, 0.0f, 1.0f },
			{ (float)w - 0.5f, (float)h - 0.5f, 0.0f, 1.0f, 1.0f, 1.0f },
		};
		if (SUCCEEDED(dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(QuadV)))) {
			if (SUCCEEDED(dev->GetRenderTargetData(rtSurf, sysSurf))) {
				D3DLOCKED_RECT lr = {};
				if (SUCCEEDED(sysSurf->LockRect(&lr, nullptr, D3DLOCK_READONLY)) && lr.pBits) {
					out.width = w;
					out.height = h;
					out.rgba.resize((size_t)w * h * 4u);
					for (uint32_t y = 0; y < h; ++y) {
						const uint32_t* row = (const uint32_t*)((const uint8_t*)lr.pBits + y * (size_t)lr.Pitch);
						uint8_t* dst = out.rgba.data() + (size_t)y * w * 4u;
						for (uint32_t x = 0; x < w; ++x) {
							const uint32_t px = row[x];
							dst[x * 4 + 0] = (uint8_t)((px >> 16) & 0xFF);
							dst[x * 4 + 1] = (uint8_t)((px >> 8) & 0xFF);
							dst[x * 4 + 2] = (uint8_t)(px & 0xFF);
							dst[x * 4 + 3] = (uint8_t)((px >> 24) & 0xFF);
						}
					}
					sysSurf->UnlockRect();
					ok = true;
				}
			}
		}
	}

	S.copyStateBlock->Apply();
	for (DWORD i = 0; i < 4; ++i) {
		dev->SetRenderTarget(i, savedRt[i]);
		if (savedRt[i]) savedRt[i]->Release();
	}
	dev->SetDepthStencilSurface(savedDs);
	if (savedDs) savedDs->Release();
	dev->SetViewport(&savedVp);

	sysSurf->Release();
	rtSurf->Release();
	rtTex->Release();
	return ok;
}

bool ReadD3DTextureToRgba(IDirect3DTexture9* tex, uint32_t hintW, uint32_t hintH, bool isAssetBankStub, CpuRgbaImage& out) {
	if (!tex || !TheRenderManager || !TheRenderManager->device) return false;
	IDirect3DDevice9* dev = TheRenderManager->device;
	D3DSURFACE_DESC desc = {};
	if (FAILED(tex->GetLevelDesc(0, &desc))) return false;
	const uint32_t targetW = std::clamp(isAssetBankStub && hintW > 0 ? hintW : desc.Width, 1u, 2048u);
	const uint32_t targetH = std::clamp(isAssetBankStub && hintH > 0 ? hintH : desc.Height, 1u, 2048u);

	if (!isAssetBankStub && desc.Pool != D3DPOOL_DEFAULT) {
		IDirect3DSurface9* srcSurf = nullptr;
		IDirect3DSurface9* sysSurf = nullptr;
		bool ok = false;
		if (SUCCEEDED(tex->GetSurfaceLevel(0, &srcSurf)) && srcSurf &&
			SUCCEEDED(dev->CreateOffscreenPlainSurface(targetW, targetH, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &sysSurf, nullptr)) && sysSurf &&
			SUCCEEDED(D3DXLoadSurfaceFromSurface(sysSurf, nullptr, nullptr, srcSurf, nullptr, nullptr, D3DX_FILTER_BOX, 0))) {
			D3DLOCKED_RECT lr = {};
			if (SUCCEEDED(sysSurf->LockRect(&lr, nullptr, D3DLOCK_READONLY)) && lr.pBits) {
				out.width = targetW;
				out.height = targetH;
				out.rgba.resize((size_t)targetW * targetH * 4u);
				for (uint32_t y = 0; y < targetH; ++y) {
					const uint32_t* row = (const uint32_t*)((const uint8_t*)lr.pBits + y * (size_t)lr.Pitch);
					uint8_t* dst = out.rgba.data() + (size_t)y * targetW * 4u;
					for (uint32_t x = 0; x < targetW; ++x) {
						const uint32_t px = row[x];
						dst[x * 4 + 0] = (uint8_t)((px >> 16) & 0xFF);
						dst[x * 4 + 1] = (uint8_t)((px >> 8) & 0xFF);
						dst[x * 4 + 2] = (uint8_t)(px & 0xFF);
						dst[x * 4 + 3] = (uint8_t)((px >> 24) & 0xFF);
					}
				}
				sysSurf->UnlockRect();
				ok = true;
			}
		}
		if (sysSurf) sysSurf->Release();
		if (srcSurf) srcSurf->Release();
		if (ok) return true;
	}
	return BlitTextureAndReadback(dev, tex, targetW, targetH, out);
}

bool ReadDdsFileToRgba(const std::string& filePath, CpuRgbaImage& out) {
	if (!TheRenderManager || !TheRenderManager->device) return false;
	std::ifstream file(ResolveGamePath(filePath), std::ios::binary);
	if (!file) return false;
	std::vector<char> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
	if (bytes.empty()) return false;
	char why[256] = {};
	DdsTranscode::ToLegacy(bytes, why, sizeof(why));

	D3DXIMAGE_INFO info = {};
	if (FAILED(D3DXGetImageInfoFromFileInMemory(bytes.data(), (UINT)bytes.size(), &info)) || info.Width == 0 || info.Height == 0)
		return false;
	const UINT w = (std::min)(info.Width, 2048u);
	const UINT h = (std::min)(info.Height, 2048u);
	IDirect3DTexture9* tex = nullptr;
	if (FAILED(D3DXCreateTextureFromFileInMemoryEx(TheRenderManager->device, bytes.data(), (UINT)bytes.size(),
		w, h, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, D3DX_FILTER_BOX, D3DX_FILTER_BOX, 0, nullptr, nullptr, &tex)) || !tex)
		return false;
	D3DLOCKED_RECT lr = {};
	bool ok = false;
	if (SUCCEEDED(tex->LockRect(0, &lr, nullptr, D3DLOCK_READONLY)) && lr.pBits) {
		out.width = w;
		out.height = h;
		out.rgba.resize((size_t)w * h * 4u);
		for (uint32_t y = 0; y < h; ++y) {
			const uint32_t* row = (const uint32_t*)((const uint8_t*)lr.pBits + y * (size_t)lr.Pitch);
			uint8_t* dst = out.rgba.data() + (size_t)y * w * 4u;
			for (uint32_t x = 0; x < w; ++x) {
				const uint32_t px = row[x];
				dst[x * 4 + 0] = (uint8_t)((px >> 16) & 0xFF);
				dst[x * 4 + 1] = (uint8_t)((px >> 8) & 0xFF);
				dst[x * 4 + 2] = (uint8_t)(px & 0xFF);
				dst[x * 4 + 3] = (uint8_t)((px >> 24) & 0xFF);
			}
		}
		tex->UnlockRect(0);
		ok = true;
	}
	tex->Release();
	return ok;
}

void DownsampleBox(const CpuRgbaImage& src, uint32_t dstW, uint32_t dstH, CpuRgbaImage& dst) {
	dst.width = dstW;
	dst.height = dstH;
	dst.rgba.resize((size_t)dstW * dstH * 4u);
	if (!src.valid()) return;
	for (uint32_t y = 0; y < dstH; ++y) {
		const uint32_t sy0 = (uint32_t)((uint64_t)y * src.height / dstH);
		const uint32_t sy1 = (std::max)(sy0 + 1u, (uint32_t)((uint64_t)(y + 1u) * src.height / dstH));
		for (uint32_t x = 0; x < dstW; ++x) {
			const uint32_t sx0 = (uint32_t)((uint64_t)x * src.width / dstW);
			const uint32_t sx1 = (std::max)(sx0 + 1u, (uint32_t)((uint64_t)(x + 1u) * src.width / dstW));
			uint32_t sum[4] = {};
			uint32_t cnt = 0;
			for (uint32_t sy = sy0; sy < sy1 && sy < src.height; ++sy) {
				for (uint32_t sx = sx0; sx < sx1 && sx < src.width; ++sx) {
					const uint8_t* p = &src.rgba[((size_t)sy * src.width + sx) * 4u];
					sum[0] += p[0]; sum[1] += p[1]; sum[2] += p[2]; sum[3] += p[3];
					++cnt;
				}
			}
			uint8_t* out = &dst.rgba[((size_t)y * dstW + x) * 4u];
			if (cnt > 0) {
				out[0] = (uint8_t)(sum[0] / cnt);
				out[1] = (uint8_t)(sum[1] / cnt);
				out[2] = (uint8_t)(sum[2] / cnt);
				out[3] = (uint8_t)(sum[3] / cnt);
			}
		}
	}
}

void SampleRgbaBilinear(const CpuRgbaImage& img, float u, float v, float out[4]) {
	if (!img.valid()) { out[0] = out[1] = out[2] = 0.5f; out[3] = 1.0f; return; }
	const float fx = std::clamp(u, 0.0f, 1.0f) * (float)(img.width - 1u);
	const float fy = std::clamp(v, 0.0f, 1.0f) * (float)(img.height - 1u);
	const uint32_t x0 = (uint32_t)fx, y0 = (uint32_t)fy;
	const uint32_t x1 = (std::min)(x0 + 1u, img.width - 1u);
	const uint32_t y1 = (std::min)(y0 + 1u, img.height - 1u);
	const float tx = fx - (float)x0, ty = fy - (float)y0;
	const uint8_t* p00 = &img.rgba[((size_t)y0 * img.width + x0) * 4u];
	const uint8_t* p10 = &img.rgba[((size_t)y0 * img.width + x1) * 4u];
	const uint8_t* p01 = &img.rgba[((size_t)y1 * img.width + x0) * 4u];
	const uint8_t* p11 = &img.rgba[((size_t)y1 * img.width + x1) * 4u];
	for (int c = 0; c < 4; ++c) {
		const float top = p00[c] + (p10[c] - p00[c]) * tx;
		const float bot = p01[c] + (p11[c] - p01[c]) * tx;
		out[c] = (top + (bot - top) * ty) / 255.0f;
	}
}

IDirect3DTexture9* LiveD3DOf(const NiSourceTexture* st) {
	if (!st || !st->rendererData || !st->rendererData->dTexture) return nullptr;
	if (st->rendererData->dTexture->GetType() != D3DRTYPE_TEXTURE) return nullptr;
	return (IDirect3DTexture9*)st->rendererData->dTexture;
}

void AcquireBaseRmaos(const TargetPart& part) {
	S.loadedRmaosPath = part.normDiffuse;
	S.rmaosStatus = MaterialEditorBridge::QueryRmaos(part.normDiffuse);
	S.baseFull = {};
	S.basePreview = {};

	// 1. Existing loose _rmaos.dds on disk (highest priority, lossless decode)
	if (S.rmaosStatus.hasLoose && ReadDdsFileToRgba(ResolveGamePath(S.rmaosStatus.activeFile), S.baseFull)) {
		S.baseFull.sourceDesc = "Existing loose file: " + S.rmaosStatus.activeFile;
	}
	// 2. Existing BSA / loaded _rmaos texture in memory
	else if (S.rmaosStatus.liveTex &&
	         ReadD3DTextureToRgba(S.rmaosStatus.liveTex, S.rmaosStatus.assetWidth, S.rmaosStatus.assetHeight,
	                              S.rmaosStatus.isAssetBankStub, S.baseFull)) {
		S.baseFull.sourceDesc = S.rmaosStatus.hasBsa ? ("BSA sidecar: " + S.rmaosStatus.activeFile) : "Loaded _rmaos texture";
	}
	// 3. Synthesize starting base RMAOS from normal alpha (gloss), _m env mask, and diffuse luma
	else {
		CpuRgbaImage diffImg, normImg, maskImg;
		const bool haveDiff = ReadD3DTextureToRgba(part.diffD3D, 0, 0, false, diffImg);
		const bool haveNorm = ReadD3DTextureToRgba(part.normD3D, 0, 0, false, normImg);
		const bool haveMask = ReadD3DTextureToRgba(part.envMaskD3D, 0, 0, false, maskImg);

		uint32_t w = haveDiff ? diffImg.width : (haveNorm ? normImg.width : 512u);
		uint32_t h = haveDiff ? diffImg.height : (haveNorm ? normImg.height : 512u);
		w = std::clamp(w, 64u, 1024u);
		h = std::clamp(h, 64u, 1024u);
		S.baseFull.width = w;
		S.baseFull.height = h;
		S.baseFull.rgba.resize((size_t)w * h * 4u);

		for (uint32_t y = 0; y < h; ++y) {
			const float v = (y + 0.5f) / (float)h;
			for (uint32_t x = 0; x < w; ++x) {
				const float u = (x + 0.5f) / (float)w;
				float dp[4] = { 0.5f, 0.5f, 0.5f, 1.0f };
				float np[4] = { 0.5f, 0.5f, 1.0f, 0.35f };
				float mp[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
				if (haveDiff) SampleRgbaBilinear(diffImg, u, v, dp);
				if (haveNorm) SampleRgbaBilinear(normImg, u, v, np);
				if (haveMask) SampleRgbaBilinear(maskImg, u, v, mp);

				const float diffLuma = 0.2126f * dp[0] + 0.7152f * dp[1] + 0.0722f * dp[2];
				const float gloss = np[3];
				const float rough = haveNorm
					? std::clamp(1.0f - gloss, 0.08f, 0.95f)
					: std::clamp(0.70f - 0.30f * diffLuma, 0.15f, 0.92f);

				float metal = 0.0f;
				if (haveMask) {
					metal = std::clamp(0.2126f * mp[0] + 0.7152f * mp[1] + 0.0722f * mp[2], 0.0f, 1.0f);
				} else if (part.hasEnvMap) {
					metal = std::clamp(gloss * std::clamp(part.envMapScale, 0.2f, 1.0f), 0.0f, 1.0f);
				}

				const float ao = haveDiff ? std::clamp(0.75f + 0.25f * diffLuma, 0.25f, 1.0f) : 1.0f;

				uint8_t* dst = &S.baseFull.rgba[((size_t)y * w + x) * 4u];
				dst[0] = (uint8_t)(rough * 255.0f + 0.5f);
				dst[1] = (uint8_t)(metal * 255.0f + 0.5f);
				dst[2] = (uint8_t)(ao * 255.0f + 0.5f);
				dst[3] = 255u; // GpuWorld.frag reads plainF0 = 0.04 * rmaos.a
			}
		}
		S.baseFull.sourceDesc = "Synthesized from diffuse/normal/_m maps (no existing _rmaos.dds)";
	}

	const uint32_t pw = (std::min)(S.baseFull.width, 256u);
	const uint32_t ph = (std::min)(S.baseFull.height, 256u);
	DownsampleBox(S.baseFull, pw, ph, S.basePreview);
}

void GradeRgba(const CpuRgbaImage& src, const RmaosParams& p, std::vector<uint8_t>& outRgba) {
	const size_t n = (size_t)src.width * src.height;
	outRgba.resize(n * 4u);
	const float rMin = (std::min)(p.roughMin, p.roughMax);
	const float rMax = (std::max)(p.roughMin, p.roughMax);
	const float spec = std::clamp(p.specF0Scale, 0.0f, 1.0f);
	for (size_t i = 0; i < n; ++i) {
		const uint8_t* sp = &src.rgba[i * 4u];
		float r, m, ao;
		if (p.uniformOverride) {
			r = std::clamp(p.roughBias, rMin, rMax);
			m = std::clamp(p.metalBias, 0.0f, 1.0f);
			ao = std::clamp(1.0f - (1.0f - (float)sp[2] / 255.0f) * p.aoStrength, 0.0f, 1.0f);
		} else {
			r = std::clamp((sp[0] / 255.0f) * p.roughScale + p.roughBias, rMin, rMax);
			m = std::clamp((sp[1] / 255.0f) * p.metalScale + p.metalBias, 0.0f, 1.0f);
			ao = std::clamp(1.0f + ((sp[2] / 255.0f) - 1.0f) * p.aoStrength, 0.0f, 1.0f);
		}
		uint8_t* dp = &outRgba[i * 4u];
		dp[0] = (uint8_t)(r * 255.0f + 0.5f);
		dp[1] = (uint8_t)(m * 255.0f + 0.5f);
		dp[2] = (uint8_t)(ao * 255.0f + 0.5f);
		dp[3] = (uint8_t)(spec * (sp[3] / 255.0f) * 255.0f + 0.5f);
	}
}

void ReleasePreviewGpuFor(const std::string& normPath) {
	auto it = S.previewGpuByPath.find(normPath);
	if (it == S.previewGpuByPath.end()) return;
	if (it->second.tex) it->second.tex->Release();
	S.previewGpuByPath.erase(it);
}

void UpdateLiveRmaosPreview(const std::string& normPath) {
	if (normPath.empty() || !TheRenderManager || !TheRenderManager->device) return;
	if (S.loadedRmaosPath != normPath || !S.basePreview.valid()) {
		if (S.selectedPartIdx >= 0 && S.selectedPartIdx < (int)S.parts.size() && S.parts[S.selectedPartIdx].normDiffuse == normPath)
			AcquireBaseRmaos(S.parts[S.selectedPartIdx]);
	}
	if (S.loadedRmaosPath != normPath || !S.basePreview.valid()) return;

	const uint32_t w = S.basePreview.width, h = S.basePreview.height;
	EditorState::PreviewGpuEntry& pe = S.previewGpuByPath[normPath];
	if (!pe.tex || pe.w != w || pe.h != h) {
		if (pe.tex) {
			pe.tex->Release();
			pe.tex = nullptr;
		}
		if (FAILED(TheRenderManager->device->CreateTexture(w, h, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &pe.tex, nullptr)) || !pe.tex)
			return;
		pe.w = w;
		pe.h = h;
	}

	std::vector<uint8_t> graded;
	GradeRgba(S.basePreview, S.rmaosParams, graded);
	D3DLOCKED_RECT lr = {};
	if (SUCCEEDED(pe.tex->LockRect(0, &lr, nullptr, 0)) && lr.pBits) {
		for (uint32_t y = 0; y < h; ++y) {
			uint32_t* dst = (uint32_t*)((uint8_t*)lr.pBits + y * (size_t)lr.Pitch);
			const uint8_t* src = graded.data() + (size_t)y * w * 4u;
			for (uint32_t x = 0; x < w; ++x) {
				dst[x] = ((uint32_t)src[x * 4 + 3] << 24) |
				         ((uint32_t)src[x * 4 + 0] << 16) |
				         ((uint32_t)src[x * 4 + 1] << 8)  |
				         ((uint32_t)src[x * 4 + 2]);
			}
		}
		pe.tex->UnlockRect(0);
	}

	MaterialEditorBridge::SetLiveRmaosPreview(normPath, pe.tex);
	S.livePreviewPaths.insert(normPath);
	S.rmaosPreviewActive = true;
}

// ---- DDS Mipmap Chain + BC3/RGBA8 Encoder ------------------------------------------------------------------------------------

void WriteU32LE(uint8_t* dst, uint32_t v) { memcpy(dst, &v, 4); }

void BuildDdsBytes(const CpuRgbaImage& src, const RmaosParams& p, std::vector<char>& outDds) {
	uint32_t cap = 4096u;
	if (p.saveRes == 1) cap = 1024u;
	else if (p.saveRes == 2) cap = 512u;
	else if (p.saveRes == 3) cap = 256u;

	CpuRgbaImage sized;
	if (src.width > cap || src.height > cap) {
		const float scale = (std::min)((float)cap / (float)src.width, (float)cap / (float)src.height);
		const uint32_t tw = (std::max)(4u, ((uint32_t)(src.width * scale) + 3u) & ~3u);
		const uint32_t th = (std::max)(4u, ((uint32_t)(src.height * scale) + 3u) & ~3u);
		DownsampleBox(src, tw, th, sized);
	} else {
		sized = src;
	}
	if (p.saveFormat == 0 && ((sized.width & 3u) != 0 || (sized.height & 3u) != 0)) {
		const uint32_t aw = (std::max)(4u, (sized.width + 3u) & ~3u);
		const uint32_t ah = (std::max)(4u, (sized.height + 3u) & ~3u);
		CpuRgbaImage aligned;
		DownsampleBox(sized, aw, ah, aligned);
		sized = std::move(aligned);
	}

	CpuRgbaImage mip0;
	mip0.width = sized.width;
	mip0.height = sized.height;
	GradeRgba(sized, p, mip0.rgba);

	std::vector<CpuRgbaImage> mips;
	mips.push_back(std::move(mip0));
	while (mips.back().width > 1u || mips.back().height > 1u) {
		const CpuRgbaImage& prev = mips.back();
		const uint32_t nw = (std::max)(1u, prev.width >> 1);
		const uint32_t nh = (std::max)(1u, prev.height >> 1);
		CpuRgbaImage next;
		next.width = nw;
		next.height = nh;
		next.rgba.resize((size_t)nw * nh * 4u);
		for (uint32_t y = 0; y < nh; ++y) {
			const uint32_t y0 = (std::min)(y * 2u, prev.height - 1u);
			const uint32_t y1 = (std::min)(y * 2u + 1u, prev.height - 1u);
			for (uint32_t x = 0; x < nw; ++x) {
				const uint32_t x0 = (std::min)(x * 2u, prev.width - 1u);
				const uint32_t x1 = (std::min)(x * 2u + 1u, prev.width - 1u);
				const uint8_t* p00 = &prev.rgba[((size_t)y0 * prev.width + x0) * 4u];
				const uint8_t* p10 = &prev.rgba[((size_t)y0 * prev.width + x1) * 4u];
				const uint8_t* p01 = &prev.rgba[((size_t)y1 * prev.width + x0) * 4u];
				const uint8_t* p11 = &prev.rgba[((size_t)y1 * prev.width + x1) * 4u];
				uint8_t* dp = &next.rgba[((size_t)y * nw + x) * 4u];
				for (int c = 0; c < 4; ++c) dp[c] = (uint8_t)(((uint32_t)p00[c] + p10[c] + p01[c] + p11[c] + 2u) >> 2);
			}
		}
		mips.push_back(std::move(next));
	}

	const bool useBc3 = (p.saveFormat == 0);
	size_t payloadBytes = 0;
	for (const auto& m : mips) {
		if (useBc3) payloadBytes += (size_t)((m.width + 3u) / 4u) * ((m.height + 3u) / 4u) * 16u;
		else        payloadBytes += (size_t)m.width * m.height * 4u;
	}

	outDds.assign(128u + payloadBytes, 0);
	uint8_t* hdr = (uint8_t*)outDds.data();
	memcpy(hdr, "DDS ", 4);
	uint8_t* d = hdr + 4;
	WriteU32LE(d + 0, 124u); // dwSize
	const uint32_t flags = 0x1u | 0x2u | 0x4u | 0x1000u | 0x20000u | (useBc3 ? 0x80000u : 0x8u); // CAPS|H|W|PF|MIPMAP|LINEARSIZE/PITCH
	WriteU32LE(d + 4, flags);
	WriteU32LE(d + 8, mips[0].height);
	WriteU32LE(d + 12, mips[0].width);
	const uint32_t pitchOrLinear = useBc3
		? ((mips[0].width + 3u) / 4u) * ((mips[0].height + 3u) / 4u) * 16u
		: mips[0].width * 4u;
	WriteU32LE(d + 16, pitchOrLinear);
	WriteU32LE(d + 24, (uint32_t)mips.size()); // dwMipMapCount
	uint8_t* pf = d + 72;
	WriteU32LE(pf + 0, 32u);
	if (useBc3) {
		WriteU32LE(pf + 4, 0x4u); // DDPF_FOURCC
		memcpy(pf + 8, "DXT5", 4);
	} else {
		WriteU32LE(pf + 4, 0x41u); // DDPF_RGB | DDPF_ALPHAPIXELS
		WriteU32LE(pf + 12, 32u);
		WriteU32LE(pf + 16, 0x00FF0000u);
		WriteU32LE(pf + 20, 0x0000FF00u);
		WriteU32LE(pf + 24, 0x000000FFu);
		WriteU32LE(pf + 28, 0xFF000000u);
	}
	WriteU32LE(d + 104, 0x1000u | 0x400000u | 0x8u); // TEXTURE | MIPMAP | COMPLEX

	uint8_t* dst = hdr + 128;
	for (const auto& m : mips) {
		if (useBc3) {
			const uint32_t bxCount = (m.width + 3u) / 4u;
			const uint32_t byCount = (m.height + 3u) / 4u;
			for (uint32_t by = 0; by < byCount; ++by) {
				for (uint32_t bx = 0; bx < bxCount; ++bx) {
					uint8_t px[16][4];
					for (uint32_t py = 0; py < 4u; ++py) {
						const uint32_t sy = (std::min)(by * 4u + py, m.height - 1u);
						for (uint32_t pxIdx = 0; pxIdx < 4u; ++pxIdx) {
							const uint32_t sx = (std::min)(bx * 4u + pxIdx, m.width - 1u);
							const uint8_t* sp = &m.rgba[((size_t)sy * m.width + sx) * 4u];
							px[py * 4u + pxIdx][0] = sp[0];
							px[py * 4u + pxIdx][1] = sp[1];
							px[py * 4u + pxIdx][2] = sp[2];
							px[py * 4u + pxIdx][3] = sp[3];
						}
					}
					DdsTranscode::EncodeBC3(px, dst);
					dst += 16;
				}
			}
		} else {
			for (uint32_t y = 0; y < m.height; ++y) {
				for (uint32_t x = 0; x < m.width; ++x) {
					const uint8_t* sp = &m.rgba[((size_t)y * m.width + x) * 4u];
					const uint32_t bgra = ((uint32_t)sp[3] << 24) | ((uint32_t)sp[0] << 16) | ((uint32_t)sp[1] << 8) | (uint32_t)sp[2];
					WriteU32LE(dst, bgra);
					dst += 4;
				}
			}
		}
	}
}

bool WriteRmaosToDiskAndHotReload(const std::string& normPath, const std::string& targetRelOrAbs, const RmaosParams& params, bool makeBackup) {
	if (!IsSafeTexturesSubpath(targetRelOrAbs)) {
		SetStatus("Refusing unsafe output path outside Data\\textures\\: " + targetRelOrAbs, true);
		return false;
	}
	if (S.loadedRmaosPath != normPath || !S.baseFull.valid()) {
		if (S.selectedPartIdx >= 0 && S.selectedPartIdx < (int)S.parts.size() && S.parts[S.selectedPartIdx].normDiffuse == normPath)
			AcquireBaseRmaos(S.parts[S.selectedPartIdx]);
	}
	if (S.loadedRmaosPath != normPath || !S.baseFull.valid()) {
		SetStatus("Could not acquire source pixels for " + normPath, true);
		return false;
	}

	const std::string diskPath = ResolveGamePath(targetRelOrAbs);
	std::error_code ec;
	const std::filesystem::path fsPath(diskPath);
	if (fsPath.has_parent_path()) std::filesystem::create_directories(fsPath.parent_path(), ec);

	if (makeBackup && FileExists(diskPath)) {
		CopyFileA(diskPath.c_str(), (diskPath + ".bak").c_str(), FALSE);
	}

	std::vector<char> ddsBytes;
	BuildDdsBytes(S.baseFull, params, ddsBytes);
	if (!WriteBytesAtomic(diskPath, ddsBytes.data(), ddsBytes.size())) {
		SetStatus("Failed to write file: " + diskPath, true);
		return false;
	}

	if (!MaterialEditorBridge::CommitSavedRmaos(normPath, targetRelOrAbs, ddsBytes)) {
		SetStatus("Saved file to disk, but live GPU hot-reload failed for " + targetRelOrAbs, true);
		return false;
	}
	ReleasePreviewGpuFor(normPath);
	S.livePreviewPaths.erase(normPath);
	S.rmaosPreviewActive = false;
	S.rmaosStatus = MaterialEditorBridge::QueryRmaos(normPath);
	SetStatus("Saved & applied _rmaos map: " + targetRelOrAbs);
	return true;
}

// ---- MaterialRules User Overlay Inspection & Atomic Update (VegasShaders.materials.user.txt) --------------------------------

std::vector<std::string> TokenizeRuleLine(const std::string& line) {
	std::vector<std::string> words;
	size_t i = 0;
	while (i < line.size()) {
		while (i < line.size() && isspace((unsigned char)line[i])) ++i;
		if (i >= line.size() || line[i] == '#') break;
		if (line[i] == '"') {
			++i;
			std::string tok;
			while (i < line.size()) {
				if (line[i] == '"' && i + 1 < line.size() && line[i + 1] == '"') {
					tok.push_back('"');
					i += 2;
				} else if (line[i] == '"') {
					++i;
					break;
				} else {
					tok.push_back(line[i++]);
				}
			}
			words.push_back(std::move(tok));
		} else {
			size_t j = i;
			while (j < line.size() && !isspace((unsigned char)line[j]) && line[j] != '#') ++j;
			if (j > i) words.push_back(line.substr(i, j - i));
			i = j;
		}
	}
	return words;
}

std::string FolderOfTexture(const std::string& normPath) {
	const size_t sl = normPath.rfind('\\');
	if (sl == std::string::npos || sl < 9) return {}; // never assign all of "textures\"
	return normPath.substr(0, sl + 1);
}

std::string SanitizeClassName(const std::string& raw) {
	std::string out;
	out.reserve(raw.size());
	for (unsigned char c : raw) {
		if (isalnum(c) || c == '_' || c == '-') out.push_back((char)tolower(c));
	}
	if (out == "default") return {};
	return out;
}

bool IsMaterialDebugViewOn() {
	if (!TheShaderManager || !TheShaderManager->Shaders.PBR) return false;
	return TheShaderManager->Shaders.PBR->MaterialRulesSettings.DebugView;
}

void SetMaterialDebugView(bool on) {
	if (!TheSettingManager) return;
	if (on && TheShaderManager && TheShaderManager->Shaders.PBR && !TheShaderManager->Shaders.PBR->MaterialRulesSettings.Enabled) {
		TheSettingManager->SetSetting("Shaders.PBR.MaterialRules", "Enabled", true);
	}
	TheSettingManager->SetSetting("Shaders.PBR.MaterialRules", "DebugView", on);
	TheSettingManager->LoadSettings();
}

void RefreshUserRulesCache() {
	S.userRules.clear();
	S.userRulesLoaded = true;
	const std::string userPath = MaterialEditorBridge::UserMaterialsFilePath();
	std::ifstream in(userPath, std::ios::binary);
	if (!in) return;
	std::string line;
	int lineIdx = 0;
	while (std::getline(in, line)) {
		if (!line.empty() && line.back() == '\r') line.pop_back();
		const std::vector<std::string> w = TokenizeRuleLine(line);
		if (w.size() >= 2) {
			const std::string k = ToLower(w[0]);
			UserRuleEntry e;
			e.lineIdx = lineIdx;
			e.kind = k;
			e.rawLine = line;
			if (k == "mesh" && w.size() >= 4) {
				e.target = w[1] + "  @  " + FileNameOf(w[2]);
				e.className = ToLower(w[3]);
				S.userRules.push_back(std::move(e));
			} else if ((k == "file" || k == "folder" || k == "keyword" || k == "pathword") && w.size() >= 3) {
				e.target = w[1];
				e.className = ToLower(w[2]);
				S.userRules.push_back(std::move(e));
			} else if (k == "class") {
				e.target = ToLower(w[1]);
				e.className = "(definition)";
				S.userRules.push_back(std::move(e));
			}
		}
		++lineIdx;
	}
}

std::string FormatClassLine(const std::string& className, const MaterialRules::Rule& r) {
	static const char* const kMetals[] = { "guess", "mask", "full", "off" };
	static const char* const kSss[] = { "none", "leaf", "cloth", "wax", "marble", "snow", "flesh", "plastic" };
	const char* mStr = (r.Metal >= 0 && r.Metal <= 3) ? kMetals[r.Metal] : "guess";
	const char* sStr = (r.Sss >= 0 && r.Sss <= 7) ? kSss[r.Sss] : "none";
	const float tr = std::clamp(r.Tint[0], 0.0f, 1.0f);
	const float tg = std::clamp(r.Tint[1], 0.0f, 1.0f);
	const float tb = std::clamp(r.Tint[2], 0.0f, 1.0f);
	char buf[512];
	if (r.RoughMin >= 0.0f && r.RoughMax >= 0.0f) {
		const float mn = (std::min)(r.RoughMin, r.RoughMax);
		const float mx = (std::max)(r.RoughMin, r.RoughMax);
		snprintf(buf, sizeof(buf),
			"class %s metal=%s strength=%.2f rough=%.2f-%.2f reflections=%.2f tint=%.2f,%.2f,%.2f authored=%s sss=%s",
			className.c_str(), mStr, std::clamp(r.Strength, 0.0f, 1.0f), mn, mx,
			std::clamp(r.Reflections, 0.0f, 2.0f), tr, tg, tb, r.ReplaceAuthored ? "replace" : "keep", sStr);
	} else {
		snprintf(buf, sizeof(buf),
			"class %s metal=%s strength=%.2f reflections=%.2f tint=%.2f,%.2f,%.2f authored=%s sss=%s",
			className.c_str(), mStr, std::clamp(r.Strength, 0.0f, 1.0f),
			std::clamp(r.Reflections, 0.0f, 2.0f), tr, tg, tb, r.ReplaceAuthored ? "replace" : "keep", sStr);
	}
	return std::string(buf);
}

bool UpsertUserRulesBatch(const std::vector<PendingRuleWrite>& writes, bool makeBackup, bool clearAllLive = false) {
	if (writes.empty()) return false;
	const std::string userPath = MaterialEditorBridge::UserMaterialsFilePath();

	// Deduplicate incoming writes (last write wins for same target).
	std::vector<PendingRuleWrite> classWrites;
	std::vector<PendingRuleWrite> ruleWrites;
	for (const PendingRuleWrite& w : writes) {
		if (w.kind == PendingRuleWrite::Kind::CustomClass) {
			bool replaced = false;
			for (PendingRuleWrite& cw : classWrites) {
				if (ToLower(cw.className) == ToLower(w.className)) { cw = w; replaced = true; break; }
			}
			if (!replaced) classWrites.push_back(w);
		} else {
			bool replaced = false;
			for (PendingRuleWrite& rw : ruleWrites) {
				if (rw.kind != w.kind) continue;
				if (w.kind == PendingRuleWrite::Kind::FileRule && rw.path == w.path) { rw = w; replaced = true; break; }
				if (w.kind == PendingRuleWrite::Kind::FolderRule && rw.path == w.path) { rw = w; replaced = true; break; }
				if (w.kind == PendingRuleWrite::Kind::MeshRule &&
					MaterialRules::NormalizeMeshName(rw.meshName.c_str()) == MaterialRules::NormalizeMeshName(w.meshName.c_str()) &&
					rw.path == w.path) { rw = w; replaced = true; break; }
			}
			if (!replaced) ruleWrites.push_back(w);
		}
	}

	std::vector<std::string> lines;
	bool hasHeader = false;
	{
		std::ifstream in(userPath, std::ios::binary);
		std::string line;
		while (std::getline(in, line)) {
			if (!line.empty() && line.back() == '\r') line.pop_back();
			if (line.find("Vegas Shaders user material overrides") != std::string::npos) hasHeader = true;
			const std::vector<std::string> words = TokenizeRuleLine(line);
			bool drop = false;
			if (!words.empty()) {
				const std::string k = ToLower(words[0]);
				if (k == "class" && words.size() >= 2) {
					const std::string nm = ToLower(words[1]);
					for (const auto& cw : classWrites)
						if (ToLower(cw.className) == nm) { drop = true; break; }
				} else if (k == "file" && words.size() >= 3) {
					const std::string np = MaterialRules::Normalize(words[1].c_str());
					for (const auto& rw : ruleWrites)
						if (rw.kind == PendingRuleWrite::Kind::FileRule && rw.path == np) { drop = true; break; }
				} else if (k == "folder" && words.size() >= 3) {
					std::string fp = MaterialRules::Normalize(words[1].c_str());
					if (!fp.empty() && fp.back() != '\\') fp += '\\';
					for (const auto& rw : ruleWrites)
						if (rw.kind == PendingRuleWrite::Kind::FolderRule && rw.path == fp) { drop = true; break; }
				} else if (k == "mesh" && words.size() >= 4) {
					const std::string nm = MaterialRules::NormalizeMeshName(words[1].c_str());
					const std::string np = (words[2] == "*") ? std::string("*") : MaterialRules::Normalize(words[2].c_str());
					for (const auto& rw : ruleWrites)
						if (rw.kind == PendingRuleWrite::Kind::MeshRule &&
							MaterialRules::NormalizeMeshName(rw.meshName.c_str()) == nm && rw.path == np) { drop = true; break; }
				}
			}
			if (!drop) lines.push_back(std::move(line));
		}
	}

	if (makeBackup && FileExists(userPath)) {
		CopyFileA(userPath.c_str(), (userPath + ".bak").c_str(), FALSE);
	}

	if (!hasHeader) {
		std::vector<std::string> hdr = {
			"# Vegas Shaders user material overrides (auto-loaded on top of VegasShaders.materials.txt; safe across VS updates)",
			"# Supported lines: class <name> ..., file <diffuse.dds> <class>, folder <dir\\> <class> [final], mesh \"<mesh>\" <diffuse.dds|*> <class>",
			""
		};
		lines.insert(lines.begin(), hdr.begin(), hdr.end());
	}

	// Keep custom class definitions ahead of rules so MaterialRules::Table resolves them in a single pass.
	size_t insertClassAt = 0;
	while (insertClassAt < lines.size()) {
		const std::vector<std::string> w = TokenizeRuleLine(lines[insertClassAt]);
		if (w.empty() || ToLower(w[0]) == "class") ++insertClassAt;
		else break;
	}
	for (const auto& cw : classWrites) {
		lines.insert(lines.begin() + (ptrdiff_t)insertClassAt, FormatClassLine(cw.className, cw.customRule));
		++insertClassAt;
	}

	while (!lines.empty() && lines.back().empty()) lines.pop_back();
	for (const auto& rw : ruleWrites) {
		if (rw.kind == PendingRuleWrite::Kind::FileRule) {
			lines.push_back("file " + MaterialRules::QuoteToken(rw.path) + " " + rw.className);
		} else if (rw.kind == PendingRuleWrite::Kind::FolderRule) {
			lines.push_back("folder " + MaterialRules::QuoteToken(rw.path) + " " + rw.className + " final");
		} else if (rw.kind == PendingRuleWrite::Kind::MeshRule) {
			lines.push_back("mesh " + MaterialRules::QuoteToken(rw.meshName) + " " + MaterialRules::QuoteToken(rw.path) + " " + rw.className);
		}
	}

	std::error_code ec;
	const std::filesystem::path fsUser(userPath);
	if (fsUser.has_parent_path()) std::filesystem::create_directories(fsUser.parent_path(), ec);

	std::ostringstream doc;
	for (const std::string& l : lines) doc << l << "\r\n";
	const std::string content = doc.str();
	if (!WriteBytesAtomic(userPath, content.data(), content.size())) {
		SetStatus("Failed to write user rules file: " + userPath, true);
		return false;
	}

	if (clearAllLive) {
		MaterialEditorBridge::ClearAllLiveRuleOverrides();
		S.liveTexMap.clear();
		S.liveMeshMap.clear();
		S.liveRulePaths.clear();
	} else {
		for (const auto& rw : ruleWrites) {
			if (rw.kind == PendingRuleWrite::Kind::FileRule) {
				MaterialEditorBridge::ClearLiveRuleOverride(rw.path);
				S.liveTexMap.erase(rw.path);
				S.liveRulePaths.erase(rw.path);
			} else if (rw.kind == PendingRuleWrite::Kind::MeshRule) {
				const std::string nm = MaterialRules::NormalizeMeshName(rw.meshName.c_str());
				MaterialEditorBridge::ClearLiveMeshRuleOverride(nm, rw.path);
				S.liveMeshMap.erase(MaterialRules::MakeMeshKey(nm, rw.path));
			} else if (rw.kind == PendingRuleWrite::Kind::FolderRule) {
				for (auto it = S.liveTexMap.begin(); it != S.liveTexMap.end(); ) {
					if (it->first.compare(0, rw.path.size(), rw.path) == 0) {
						MaterialEditorBridge::ClearLiveRuleOverride(it->first);
						S.liveRulePaths.erase(it->first);
						it = S.liveTexMap.erase(it);
					} else {
						++it;
					}
				}
			}
		}
	}
	MaterialEditorBridge::ReloadMaterialRulesFromDisk();
	RefreshUserRulesCache();
	S.loadedPartKey.clear();
	S.ruleHasOverride = false;
	S.ruleDirty = false;
	return true;
}

bool DeleteUserRuleLine(int targetLineIdx) {
	const std::string userPath = MaterialEditorBridge::UserMaterialsFilePath();
	std::vector<std::string> lines;
	{
		std::ifstream in(userPath, std::ios::binary);
		if (!in) return false;
		std::string line;
		while (std::getline(in, line)) {
			if (!line.empty() && line.back() == '\r') line.pop_back();
			lines.push_back(std::move(line));
		}
	}
	if (targetLineIdx < 0 || targetLineIdx >= (int)lines.size()) return false;
	CopyFileA(userPath.c_str(), (userPath + ".bak").c_str(), FALSE);
	lines.erase(lines.begin() + targetLineIdx);

	std::ostringstream doc;
	for (const std::string& l : lines) doc << l << "\r\n";
	const std::string content = doc.str();
	if (!WriteBytesAtomic(userPath, content.data(), content.size())) {
		SetStatus("Failed to update " + FileNameOf(userPath), true);
		return false;
	}
	MaterialEditorBridge::ReloadMaterialRulesFromDisk();
	RefreshUserRulesCache();
	S.loadedPartKey.clear();
	SetStatus("Removed rule from " + FileNameOf(userPath) + " and reloaded.");
	return true;
}

void ApplyTrackedLiveTex(const std::string& normPath, const MaterialRules::Rule& rule, std::vector<LiveOverrideBackup>* undoOut) {
	if (normPath.empty()) return;
	if (undoOut) {
		LiveOverrideBackup b;
		b.isMesh = false;
		b.normPath = normPath;
		auto it = S.liveTexMap.find(normPath);
		if (it != S.liveTexMap.end()) { b.hadPrev = true; b.prevRule = it->second; }
		undoOut->push_back(std::move(b));
	}
	S.liveTexMap[normPath] = rule;
	S.liveRulePaths.insert(normPath);
	MaterialEditorBridge::SetLiveRuleOverride(normPath, rule);
}

void ApplyTrackedLiveMesh(const std::string& rawMeshName, const std::string& normPath, const MaterialRules::Rule& rule, std::vector<LiveOverrideBackup>* undoOut) {
	const std::string normMesh = MaterialRules::NormalizeMeshName(rawMeshName.c_str());
	if (normMesh.empty() || normPath.empty()) return;
	const std::string key = MaterialRules::MakeMeshKey(normMesh, normPath);
	if (undoOut) {
		LiveOverrideBackup b;
		b.isMesh = true;
		b.normMesh = normMesh;
		b.normPath = normPath;
		auto it = S.liveMeshMap.find(key);
		if (it != S.liveMeshMap.end()) { b.hadPrev = true; b.prevRule = it->second; }
		undoOut->push_back(std::move(b));
	}
	S.liveMeshMap[key] = rule;
	MaterialEditorBridge::SetLiveMeshRuleOverride(normMesh, normPath, rule);
}

void ClearAllTrackedLiveRules() {
	MaterialEditorBridge::ClearAllLiveRuleOverrides();
	S.liveTexMap.clear();
	S.liveMeshMap.clear();
	S.liveRulePaths.clear();
	S.stagedWrites.clear();
	S.paintUndo.clear();
	S.ruleHasOverride = false;
	S.ruleDirty = false;
	S.loadedPartKey.clear();
}

void ResetEntireDialog() {
	// Revert all unsaved material rule overrides, staged paint writes, and undo history.
	ClearAllTrackedLiveRules();

	// Revert all unsaved _rmaos.dds GPU previews and release their D3D9 textures cleanly.
	MaterialEditorBridge::ClearAllLiveRmaosPreviews();
	for (auto& kv : S.previewGpuByPath) {
		if (kv.second.tex) kv.second.tex->Release();
	}
	S.previewGpuByPath.clear();
	S.livePreviewPaths.clear();
	S.rmaosPreviewActive = false;
	S.rmaosParams = RmaosParams();
	S.rmaosStatus = MaterialEditorBridge::RmaosStatus();
	S.loadedRmaosPath.clear();
	S.baseFull = CpuRgbaImage();
	S.basePreview = CpuRgbaImage();

	// Exit Paint/Pick modes and turn off Material Debug View.
	S.paintMode = false;
	S.picking = false;
	S.pickSkipFrames = 0;
	S.pickFailMsgUntilMs = 0.0;
	S.menuHiddenForPick = false;
	S.paintRestoresDebugView = false;
	S.debugViewBeforePaint = false;
	S.autoDebugViewOnPaint = true;
	if (IsMaterialDebugViewOn()) SetMaterialDebugView(false);

	// Release picked object/part textures and restore all dialog controls/filters to defaults.
	for (TargetPart& tp : S.parts) tp.ReleaseTex();
	S.parts.clear();
	S.useEquippedWeapon = false;
	S.origin = TargetOrigin::None;
	S.objectLabel.clear();
	S.selectedPartIdx = 0;
	S.applyAllParts = false;
	S.lastWeaponPollMs = 0.0;
	S.lastWeaponFormId = 0;

	S.brushClassName = "metal";
	S.assignScope = AssignScope::Texture;
	S.paintScope = AssignScope::Texture;
	S.classFilter[0] = '\0';
	S.customClassName[0] = '\0';
	S.userRuleFilter[0] = '\0';
	snprintf(S.exportOverrideName, sizeof(S.exportOverrideName), "MyMod_Materials");

	S.hover = HoverInfo();
	S.lastHoverMs = 0.0;
	S.lastHoverMouseX = -1.0f;
	S.lastHoverMouseY = -1.0f;
	S.lastHoverGeo = nullptr;
	S.lastHoverRev = 0u;

	S.editRule = MaterialRules::Rule();
	S.matchInfo = MaterialEditorBridge::RuleMatchInfo();
	S.ruleIsFile = false;
	S.ruleLivePreview = true;
	S.modal = ModalState();
	S.requestSelectRmaosTab = false;

	S.userRulesLoaded = false;
	S.overrideFilesRevision = 0u;
	S.legendRevision = 0u;
	S.classesRevision = 0u;

	SetStatus("Cancelled all unsaved changes and reset the Material Editor dialog.");
}

bool UndoLastPaintStroke() {
	if (S.paintUndo.empty()) return false;
	const PaintStroke stroke = std::move(S.paintUndo.back());
	S.paintUndo.pop_back();
	for (auto it = stroke.liveChanges.rbegin(); it != stroke.liveChanges.rend(); ++it) {
		if (it->isMesh) {
			const std::string key = MaterialRules::MakeMeshKey(it->normMesh, it->normPath);
			if (it->hadPrev) {
				S.liveMeshMap[key] = it->prevRule;
				MaterialEditorBridge::SetLiveMeshRuleOverride(it->normMesh, it->normPath, it->prevRule);
			} else {
				S.liveMeshMap.erase(key);
				MaterialEditorBridge::ClearLiveMeshRuleOverride(it->normMesh, it->normPath);
			}
		} else {
			if (it->hadPrev) {
				S.liveTexMap[it->normPath] = it->prevRule;
				MaterialEditorBridge::SetLiveRuleOverride(it->normPath, it->prevRule);
			} else {
				S.liveTexMap.erase(it->normPath);
				S.liveRulePaths.erase(it->normPath);
				MaterialEditorBridge::ClearLiveRuleOverride(it->normPath);
			}
		}
	}
	if (stroke.stagedStartIdx <= S.stagedWrites.size()) {
		S.stagedWrites.resize(stroke.stagedStartIdx);
	}
	S.loadedPartKey.clear();
	SetStatus("Undid: " + stroke.label);
	return true;
}

bool SaveAllStagedWrites() {
	if (S.stagedWrites.empty()) return false;
	const size_t n = S.stagedWrites.size();
	if (UpsertUserRulesBatch(S.stagedWrites, true, true)) {
		S.stagedWrites.clear();
		S.paintUndo.clear();
		char msg[160];
		snprintf(msg, sizeof(msg), "Saved %zu material assignment%s to %s", n, n == 1 ? "" : "s", FileNameOf(MaterialEditorBridge::UserMaterialsFilePath()).c_str());
		SetStatus(msg);
		return true;
	}
	return false;
}

// ---- Viewport Raycast Picker -------------------------------------------------------------------------------------------------

bool RaySphereHit(const NiPoint3& orig, const NiPoint3& dir, const NiPoint3& center, float radius, float& outTMin) {
	const NiPoint3 oc = { orig.x - center.x, orig.y - center.y, orig.z - center.z };
	const float b = oc.x * dir.x + oc.y * dir.y + oc.z * dir.z;
	const float c = oc.x * oc.x + oc.y * oc.y + oc.z * oc.z - radius * radius;
	if (c <= 0.0f) { outTMin = 0.0f; return true; }
	if (b > 0.0f) return false;
	const float disc = b * b - c;
	if (disc < 0.0f) return false;
	outTMin = (std::max)(0.0f, -b - sqrtf(disc));
	return true;
}

bool RayTriangleHit(const NiPoint3& orig, const NiPoint3& dir,
                    const NiPoint3& v0, const NiPoint3& v1, const NiPoint3& v2, float& outT) {
	const NiPoint3 e1 = { v1.x - v0.x, v1.y - v0.y, v1.z - v0.z };
	const NiPoint3 e2 = { v2.x - v0.x, v2.y - v0.y, v2.z - v0.z };
	const NiPoint3 p = dir.Cross(e2);
	const float det = e1.Dot(p);
	if (fabsf(det) < 1e-7f) return false;
	const float invDet = 1.0f / det;
	const NiPoint3 tv = { orig.x - v0.x, orig.y - v0.y, orig.z - v0.z };
	const float u = tv.Dot(p) * invDet;
	if (u < 0.0f || u > 1.0f) return false;
	const NiPoint3 q = tv.Cross(e1);
	const float v = dir.Dot(q) * invDet;
	if (v < 0.0f || u + v > 1.0f) return false;
	const float t = e2.Dot(q) * invDet;
	if (t <= 1.0e-3f) return false;
	outT = t;
	return true;
}

// UNOFFICIAL 2026-12-08: true when the geometry keeps CPU-side triangles TestGeometryExact can read (a miss there is a real miss).
bool CanTestExact(NiGeometry* g) {
	const NiGeometryData* gd = g ? g->geomData : nullptr;
	if (!gd || !gd->m_pkVertex || gd->m_usVertices < 3) return false;
	const NiGeometryBufferData* bd = gd->m_pkBuffData;
	if (!bd || !bd->IndexArray || bd->IndexCount < 3 || bd->TriCount == 0) return false;
	return bd->PrimitiveType == D3DPT_TRIANGLELIST || bd->PrimitiveType == D3DPT_TRIANGLESTRIP;
}

// Distant LOD meshes (land and object LOD) are not editable PBR targets and are huge: never let them win a pick.
bool IsLodPart(const TargetPart& part) {
	return part.normDiffuse.compare(0, 13, "textures\\lod\\") == 0 || part.normDiffuse.find("\\lod\\") != std::string::npos;
}

bool TestGeometryExact(NiGeometry* g, const NiPoint3& rayOrig, const NiPoint3& rayDir, float maxDist, float& outT) {
	const NiGeometryData* gd = g ? g->geomData : nullptr;
	if (!gd || !gd->m_pkVertex || gd->m_usVertices < 3) return false;
	const NiGeometryBufferData* bd = gd->m_pkBuffData;
	if (!bd || !bd->IndexArray || bd->IndexCount < 3 || bd->TriCount == 0) return false;

	const float scale = fabsf(g->m_worldTransform.scale) > 1e-6f ? g->m_worldTransform.scale : 1.0f;
	const float invScale = 1.0f / scale;
	const NiMatrix33& r = g->m_worldTransform.rot;
	const NiPoint3& p = g->m_worldTransform.pos;
	const NiPoint3 d = { rayOrig.x - p.x, rayOrig.y - p.y, rayOrig.z - p.z };
	const NiPoint3 locOrig = {
		(r.data[0][0] * d.x + r.data[1][0] * d.y + r.data[2][0] * d.z) * invScale,
		(r.data[0][1] * d.x + r.data[1][1] * d.y + r.data[2][1] * d.z) * invScale,
		(r.data[0][2] * d.x + r.data[1][2] * d.y + r.data[2][2] * d.z) * invScale
	};
	const NiPoint3 locDir = {
		(r.data[0][0] * rayDir.x + r.data[1][0] * rayDir.y + r.data[2][0] * rayDir.z) * invScale,
		(r.data[0][1] * rayDir.x + r.data[1][1] * rayDir.y + r.data[2][1] * rayDir.z) * invScale,
		(r.data[0][2] * rayDir.x + r.data[1][2] * rayDir.y + r.data[2][2] * rayDir.z) * invScale
	};

	const NiPoint3* verts = gd->m_pkVertex;
	const UInt16 vc = gd->m_usVertices;
	const UInt16* idx = bd->IndexArray;
	const UInt32 ic = bd->IndexCount;
	float best = maxDist;
	bool hit = false;

	if (bd->PrimitiveType == D3DPT_TRIANGLELIST) {
		const UInt32 tris = (std::min)(bd->TriCount, ic / 3u);
		for (UInt32 t = 0; t < tris; ++t) {
			const UInt16 i0 = idx[t * 3 + 0], i1 = idx[t * 3 + 1], i2 = idx[t * 3 + 2];
			if (i0 >= vc || i1 >= vc || i2 >= vc) continue;
			float dist = 0.0f;
			if (RayTriangleHit(locOrig, locDir, verts[i0], verts[i1], verts[i2], dist) && dist < best) {
				best = dist;
				hit = true;
			}
		}
	} else if (bd->PrimitiveType == D3DPT_TRIANGLESTRIP) {
		const UInt32 arrays = (bd->ArrayLengths && bd->NumArrays > 0) ? bd->NumArrays : 1u;
		UInt32 start = 0;
		for (UInt32 a = 0; a < arrays && start + 2u < ic; ++a) {
			const UInt32 len = (bd->ArrayLengths && bd->NumArrays > 0) ? bd->ArrayLengths[a] : ic;
			for (UInt32 k = 2u; k < len && start + k < ic; ++k) {
				const UInt16 i0 = idx[start + k - 2], i1 = idx[start + k - 1], i2 = idx[start + k];
				if (i0 == i1 || i1 == i2 || i0 == i2) continue;
				if (i0 >= vc || i1 >= vc || i2 >= vc) continue;
				float dist = 0.0f;
				if (RayTriangleHit(locOrig, locDir, verts[i0], verts[i1], verts[i2], dist) && dist < best) {
					best = dist;
					hit = true;
				}
			}
			start += len;
		}
	}
	if (hit) outT = best;
	return hit;
}

// UNOFFICIAL 2026-12-26: Fast zero-allocation filter & exact world bound for viewport raycasting.
// Previously RaycastSceneNode had `if (!isGeom || sPickPruneNodes) return;` with sPickPruneNodes=false,
// which skipped sphere pruning for EVERY NiGeometry in the 5x5 exterior grid and ran ExtractPartFromGeometry
// (5 std::string allocs + 3 D3D AddRef/Release) + full CPU triangle tests on thousands of off-ray meshes (~130 ms / 7 FPS).
bool IsLodRawPath(const char* p) {
	if (!p || !p[0]) return false;
	for (const char* s = p; *s; ++s) {
		if ((*s == '\\' || *s == '/') &&
		    (s[1] == 'l' || s[1] == 'L') &&
		    (s[2] == 'o' || s[2] == 'O') &&
		    (s[3] == 'd' || s[3] == 'D') &&
		    (s[4] == '\\' || s[4] == '/')) {
			return true;
		}
	}
	return false;
}

bool IsEditableGeometryFast(NiGeometry* g) {
	if (!g || (g->m_flags & NiAVObject::NiFlags::APP_CULLED)) return false;
	BSShaderProperty* prop = (BSShaderProperty*)g->GetProperty(NiProperty::PropertyType::kType_Shade);
	if (!prop) return false;
	const UInt32 vtable = *(UInt32*)prop;
	if (vtable != 0x10AE0D0 && vtable != 0x10B9910) return false;
	if (prop->ulFlags[0] & BSShaderProperty::Landscape) return false;
	BSShaderPPLightingProperty* lighting = (BSShaderPPLightingProperty*)prop;
	NiSourceTexture* diff = lighting->ppTextures[0] ? lighting->ppTextures[0][0] : nullptr;
	if (!diff || !diff->ddsPath1 || !diff->ddsPath1[0]) return false;
	if (IsLodRawPath(diff->ddsPath1)) return false;
	return true;
}

bool ComputeGeometryWorldBound(NiGeometry* g, NiPoint3& outCenter, float& outRadius) {
	// Non-skinned geometry: transform local NiGeometryData::m_kBound by m_worldTransform so stale m_kWorldBound can never cause a false miss.
	if (!g->skinInstance && g->geomData && g->geomData->m_kBound.Radius > 0.01f) {
		const float sc = fabsf(g->m_worldTransform.scale) > 1e-6f ? fabsf(g->m_worldTransform.scale) : 1.0f;
		const NiPoint3 rc = g->m_worldTransform.rot * g->geomData->m_kBound.Center;
		outCenter.x = g->m_worldTransform.pos.x + rc.x * sc;
		outCenter.y = g->m_worldTransform.pos.y + rc.y * sc;
		outCenter.z = g->m_worldTransform.pos.z + rc.z * sc;
		outRadius = g->geomData->m_kBound.Radius * sc;
		return outRadius > 0.01f;
	}
	if (g->m_kWorldBound && g->m_kWorldBound->Radius > 0.01f) {
		outCenter = g->m_kWorldBound->Center;
		outRadius = g->m_kWorldBound->Radius;
		return true;
	}
	return false;
}

struct PickStats { UInt32 nodes = 0, pruned = 0, culled = 0, geoms = 0, editable = 0, exact = 0, sphere = 0; };
static PickStats sPick;

struct PickCandidate {
	NiGeometry* g = nullptr;
	NiPoint3    center = {};
	float       radius = 0.0f;
	float       sphereT = 0.0f;
	bool        canExact = false;
};

bool RaycastAtScreenPos(float screenX, float screenY, NiGeometry*& outHitGeo, NiNode*& outWorldRoot, float& outDist, NiPoint3* outHitPos, bool logPick) {
	outHitGeo = nullptr;
	outWorldRoot = nullptr;
	outDist = 0.0f;
	NiCamera* cam = WorldSceneGraph ? WorldSceneGraph->camera : nullptr;
	if (!cam) return false;
	const ImGuiIO& io = ImGui::GetIO();
	float dispW = io.DisplaySize.x, dispH = io.DisplaySize.y;
	if ((dispW <= 1.0f || dispH <= 1.0f) && TheRenderManager && TheRenderManager->device) {
		D3DVIEWPORT9 vp = {};
		if (SUCCEEDED(TheRenderManager->device->GetViewport(&vp)) && vp.Width > 1 && vp.Height > 1) {
			dispW = (float)vp.Width; dispH = (float)vp.Height;
		}
	}
	if (dispW <= 1.0f || dispH <= 1.0f) return false;

	const NiMatrix33& axes = cam->m_worldTransform.rot;
	const NiPoint3 fwd  = { axes.data[0][0], axes.data[1][0], axes.data[2][0] };
	const NiPoint3 up   = { axes.data[0][1], axes.data[1][1], axes.data[2][1] };
	const NiPoint3 side = { axes.data[0][2], axes.data[1][2], axes.data[2][2] };
	const NiPoint3 orig = cam->m_worldTransform.pos;

	const float ndcX = 2.0f * (screenX / dispW) - 1.0f;
	const float ndcY = 1.0f - 2.0f * (screenY / dispH);
	const float width = cam->Frustum.Right - cam->Frustum.Left;
	const float height = cam->Frustum.Top - cam->Frustum.Bottom;
	const float sumX = cam->Frustum.Right + cam->Frustum.Left;
	const float sumY = cam->Frustum.Top + cam->Frustum.Bottom;
	const float vx = 0.5f * (ndcX * width + sumX);
	const float vy = 0.5f * (ndcY * height + sumY);

	NiPoint3 dir = {
		side.x * vx + up.x * vy + fwd.x,
		side.y * vx + up.y * vy + fwd.y,
		side.z * vx + up.z * vy + fwd.z
	};
	if (dir.Unitize() <= 0.0f) return false;

	NiNode* root = (NiNode*)BSShaderManager::GetShadowSceneNode(BSShaderManager::BSSM_SSN_WORLD);
	if (!root) root = WorldSceneGraph;
	if (!root) return false;
	outWorldRoot = root;

	const NiAVObject* fpRoot = Player ? Player->firstPersonNiNode : nullptr;
	constexpr float kMaxPickDist = 16000.0f;
	sPick = PickStats();

	// Reusable scratch buffers (zero heap allocations per hover tick)
	static std::vector<std::pair<NiAVObject*, int>> walkStack;
	static std::vector<PickCandidate> candidates;
	walkStack.clear();
	candidates.clear();
	if (walkStack.capacity() < 512) walkStack.reserve(512);
	if (candidates.capacity() < 64) candidates.reserve(64);

	NiNode* walkRoot = WorldSceneGraph ? WorldSceneGraph : root;
	walkStack.push_back({ walkRoot, 0 });
	while (!walkStack.empty()) {
		NiAVObject* obj = walkStack.back().first;
		const int depth = walkStack.back().second;
		walkStack.pop_back();
		if (!obj || depth > 48) continue;
		sPick.nodes++;
		if (obj == fpRoot || (obj->m_flags & NiAVObject::NiFlags::APP_CULLED)) { sPick.culled++; continue; }

		if (obj->IsGeometry()) {
			NiGeometry* g = (NiGeometry*)obj;
			sPick.geoms++;
			NiPoint3 bCenter = {};
			float bRadius = 0.0f;
			if (!ComputeGeometryWorldBound(g, bCenter, bRadius)) { sPick.pruned++; continue; }
			float sphereT = 0.0f;
			if (!RaySphereHit(orig, dir, bCenter, bRadius, sphereT) || sphereT >= kMaxPickDist) {
				sPick.pruned++;
				continue;
			}
			if (!IsEditableGeometryFast(g)) continue;
			bool dup = false;
			for (const PickCandidate& c : candidates) {
				if (c.g == g) { dup = true; break; }
			}
			if (dup) continue;
			sPick.editable++;
			candidates.push_back({ g, bCenter, bRadius, sphereT, !g->skinInstance && CanTestExact(g) });
			continue;
		}

		if (NiNode* node = obj->IsNiNode()) {
			if (node->IsKindOf(NiSwitchNode::ms_RTTI)) {
				const NiSwitchNode* sw = (const NiSwitchNode*)node;
				if (sw->m_iIndex >= 0 && sw->m_iIndex < (SInt32)node->m_children.end && node->m_children.data)
					walkStack.push_back({ node->m_children.data[sw->m_iIndex], depth + 1 });
				continue;
			}
			if (node->m_children.data && node->m_children.end > 0) {
				const UInt16 n = node->m_children.end;
				for (UInt16 i = 0; i < n; ++i) {
					if (NiAVObject* ch = node->m_children.data[i])
						walkStack.push_back({ ch, depth + 1 });
				}
			}
		}
	}

	// Sort ray-hit bounding spheres front-to-back so triangle tests early-out after the closest 1-3 meshes
	std::sort(candidates.begin(), candidates.end(), [](const PickCandidate& a, const PickCandidate& b) {
		return a.sphereT < b.sphereT;
	});

	NiGeometry* bestExact = nullptr;
	NiGeometry* bestSphere = nullptr;
	float bestExactT = kMaxPickDist;
	float bestSphereT = kMaxPickDist;

	for (const PickCandidate& c : candidates) {
		if (c.sphereT >= bestExactT) break;
		if (c.canExact) {
			float t = 0.0f;
			if (TestGeometryExact(c.g, orig, dir, bestExactT, t)) {
				sPick.exact++;
				bestExact = c.g;
				bestExactT = t;
			}
		} else {
			const float along = (c.center.x - orig.x) * dir.x + (c.center.y - orig.y) * dir.y + (c.center.z - orig.z) * dir.z;
			const float rankT = (along >= 0.0f) ? (std::max)(c.sphereT, along) : along + c.radius;
			if (rankT < bestSphereT) {
				sPick.sphere++;
				bestSphere = c.g;
				bestSphereT = rankT;
			}
		}
	}

	NiGeometry* hitGeo = (bestSphere && (!bestExact || bestSphereT < bestExactT)) ? bestSphere : bestExact;
	const float hitT = hitGeo == bestExact ? bestExactT : bestSphereT;
	if (logPick) {
		Logger::Log("Material editor pick: %s (%u nodes, %u culled, %u geometries, %u pruned, %u ray-hit editable, %u triangle hits, %u bound-only hits)",
			hitGeo ? "found one" : "found nothing", sPick.nodes, sPick.culled, sPick.geoms, sPick.pruned, sPick.editable, sPick.exact, sPick.sphere);
		if (hitGeo) {
			TargetPart named;
			if (ExtractPartFromGeometry(hitGeo, named))
				Logger::Log("Material editor pick: %s '%s' (%s) at %.0f units", hitGeo == bestExact ? "triangle hit" : "bound-only hit",
					hitGeo->m_pcName ? hitGeo->m_pcName : "?", named.normDiffuse.c_str(), hitT);
		} else {
			Logger::Log("Material editor pick: nothing under the cursor at %.0f,%.0f of %.0fx%.0f; camera %.0f %.0f %.0f, ray %.2f %.2f %.2f, frustum %.3f %.3f %.3f %.3f",
				screenX, screenY, dispW, dispH, orig.x, orig.y, orig.z, dir.x, dir.y, dir.z,
				cam->Frustum.Left, cam->Frustum.Right, cam->Frustum.Top, cam->Frustum.Bottom);
		}
	}
	if (!hitGeo) return false;
	outHitGeo = hitGeo;
	outDist = hitT;
	if (outHitPos) {
		outHitPos->x = orig.x + dir.x * hitT;
		outHitPos->y = orig.y + dir.y * hitT;
		outHitPos->z = orig.z + dir.z * hitT;
	}
	return true;
}

bool RaycastUnderCursor(NiGeometry*& outHitGeo, NiNode*& outWorldRoot, float& outDist, bool logPick) {
	const ImGuiIO& io = ImGui::GetIO();
	return RaycastAtScreenPos(io.MousePos.x, io.MousePos.y, outHitGeo, outWorldRoot, outDist, nullptr, logPick);
}

void SelectObjectFromHitGeometry(NiGeometry* hitGeo, NiNode* worldRoot, const TargetPart& hitPart) {
	// Climb to the nearest BSFadeNode parent (typical Fallout object root) so multi-part props appear together.
	NiAVObject* collectRoot = hitGeo;
	NiAVObject* walk = hitGeo->m_parent;
	for (int hop = 0; walk && hop < 4 && walk != worldRoot && walk != WorldSceneGraph; ++hop, walk = walk->m_parent) {
		if (walk->IsFadeNode()) {
			collectRoot = walk;
			break;
		}
	}

	CollectPartsFromRoot(collectRoot, false, S.parts);
	if (S.parts.empty()) S.parts.push_back(hitPart);

	S.useEquippedWeapon = false;
	S.origin = TargetOrigin::ScenePick;
	S.objectLabel = (collectRoot->m_pcName && collectRoot->m_pcName[0]) ? collectRoot->m_pcName : hitPart.meshName;
	S.selectedPartIdx = 0;
	const std::string hitMeshNorm = hitPart.hasRealMeshName ? MaterialRules::NormalizeMeshName(hitPart.meshName.c_str()) : std::string();
	for (int i = 0; i < (int)S.parts.size(); ++i) {
		if (S.parts[i].normDiffuse == hitPart.normDiffuse &&
			(!hitPart.hasRealMeshName || MaterialRules::NormalizeMeshName(S.parts[i].meshName.c_str()) == hitMeshNorm)) {
			S.selectedPartIdx = i;
			break;
		}
	}
	S.loadedRmaosPath.clear();
	S.loadedPartKey.clear();
	S.ruleDirty = false;
}

bool TryPickSceneObjectUnderCursor() {
	NiGeometry* hitGeo = nullptr;
	NiNode* root = nullptr;
	float hitDist = 0.0f;
	if (!RaycastUnderCursor(hitGeo, root, hitDist, true)) return false;
	TargetPart hitPart;
	if (!ExtractPartFromGeometry(hitGeo, hitPart)) return false;
	SelectObjectFromHitGeometry(hitGeo, root, hitPart);
	return true;
}

void UpdateHoverInspector(bool force) {
	const ImGuiIO& io = ImGui::GetIO();
	if (io.WantCaptureMouse) {
		S.hover.valid = false;
		S.lastHoverGeo = nullptr;
		return;
	}
	const double now = NowMs();
	const uint32_t rev = MaterialRules::MaterialRevision();
	const float dx = fabsf(io.MousePos.x - S.lastHoverMouseX);
	const float dy = fabsf(io.MousePos.y - S.lastHoverMouseY);
	const bool moved = (dx >= 2.0f || dy >= 2.0f);
	bool camMoved = false;
	NiPoint3 camPos = {}, camFwd = {};
	if (NiCamera* cam = WorldSceneGraph ? WorldSceneGraph->camera : nullptr) {
		camPos = cam->m_worldTransform.pos;
		const NiMatrix33& ax = cam->m_worldTransform.rot;
		camFwd = { ax.data[0][0], ax.data[1][0], ax.data[2][0] };
		camMoved = (fabsf(camPos.x - S.lastHoverCamPos.x) > 0.5f ||
		            fabsf(camPos.y - S.lastHoverCamPos.y) > 0.5f ||
		            fabsf(camPos.z - S.lastHoverCamPos.z) > 0.5f ||
		            fabsf(camFwd.x - S.lastHoverCamFwd.x) > 0.002f ||
		            fabsf(camFwd.y - S.lastHoverCamFwd.y) > 0.002f ||
		            fabsf(camFwd.z - S.lastHoverCamFwd.z) > 0.002f);
	}
	const bool revChanged = (rev != S.lastHoverRev);
	if (!force && !moved && !camMoved && !revChanged) return;
	if (!force && !revChanged && (now - S.lastHoverMs) < 25.0) return;

	S.lastHoverMs = now;
	S.lastHoverMouseX = io.MousePos.x;
	S.lastHoverMouseY = io.MousePos.y;
	S.lastHoverCamPos = camPos;
	S.lastHoverCamFwd = camFwd;

	NiGeometry* hitGeo = nullptr;
	NiNode* root = nullptr;
	float hitDist = 0.0f;
	if (!RaycastUnderCursor(hitGeo, root, hitDist, false)) {
		S.hover.valid = false;
		S.lastHoverGeo = nullptr;
		S.lastHoverRev = rev;
		return;
	}
	if (!force && !revChanged && S.hover.valid && S.lastHoverGeo == (const void*)hitGeo) {
		S.hover.hitDist = hitDist;
		return;
	}
	TargetPart hitPart;
	if (!ExtractPartFromGeometry(hitGeo, hitPart)) {
		S.hover.valid = false;
		S.lastHoverGeo = nullptr;
		S.lastHoverRev = rev;
		return;
	}
	const MaterialRules::MeshSignals sig = BuildSignalsForPart(hitPart);
	MaterialEditorBridge::RuleMatchInfo info;
	MaterialEditorBridge::QueryRuleDetailed(hitPart.normDiffuse, hitPart.hasRealMeshName ? hitPart.meshName.c_str() : nullptr, info, &sig);
	const bool sameTex = S.hover.valid && S.hover.normDiffuse == hitPart.normDiffuse;
	const bool hasRmaos = sameTex ? S.hover.hasRmaos : [&]() {
		const MaterialEditorBridge::RmaosStatus rm = MaterialEditorBridge::QueryRmaos(hitPart.normDiffuse);
		return rm.hasLoose || rm.hasBsa;
	}();

	S.hover.valid = true;
	S.hover.meshName = hitPart.meshName;
	S.hover.hasRealMeshName = hitPart.hasRealMeshName;
	S.hover.normDiffuse = hitPart.normDiffuse;
	S.hover.matchInfo = std::move(info);
	S.hover.hasRmaos = hasRmaos;
	S.hover.hitDist = hitDist;
	S.lastHoverGeo = (const void*)hitGeo;
	S.lastHoverRev = rev;
}

bool PaintObjectUnderCursor() {
	NiGeometry* hitGeo = nullptr;
	NiNode* root = nullptr;
	float hitDist = 0.0f;
	if (!RaycastUnderCursor(hitGeo, root, hitDist, false)) return false;
	TargetPart hitPart;
	if (!ExtractPartFromGeometry(hitGeo, hitPart)) return false;

	MaterialRules::Rule brushRule;
	if (!MaterialEditorBridge::FindClassRule(S.brushClassName, brushRule)) {
		SetStatus("Unknown brush class: " + S.brushClassName, true);
		return false;
	}
	if (S.paintScope == AssignScope::FolderFinal && FolderOfTexture(hitPart.normDiffuse).empty()) {
		SetStatus("Cannot assign top-level textures\\ folder; pick a texture inside a subfolder.", true);
		return false;
	}

	SelectObjectFromHitGeometry(hitGeo, root, hitPart);

	PaintStroke stroke;
	stroke.stagedStartIdx = S.stagedWrites.size();

	if (S.paintScope == AssignScope::MeshTexture && hitPart.hasRealMeshName) {
		ApplyTrackedLiveMesh(hitPart.meshName, hitPart.normDiffuse, brushRule, &stroke.liveChanges);
		PendingRuleWrite w;
		w.kind = PendingRuleWrite::Kind::MeshRule;
		w.meshName = hitPart.meshName;
		w.path = hitPart.normDiffuse;
		w.className = brushRule.Name;
		S.stagedWrites.push_back(std::move(w));
		stroke.label = "mesh '" + hitPart.meshName + "' -> " + brushRule.Name;
	} else if (S.paintScope == AssignScope::AllObjectParts) {
		std::unordered_set<std::string> doneTex;
		for (const TargetPart& tp : S.parts) {
			if (!doneTex.insert(tp.normDiffuse).second) continue;
			ApplyTrackedLiveTex(tp.normDiffuse, brushRule, &stroke.liveChanges);
			PendingRuleWrite w;
			w.kind = PendingRuleWrite::Kind::FileRule;
			w.path = tp.normDiffuse;
			w.className = brushRule.Name;
			S.stagedWrites.push_back(std::move(w));
		}
		stroke.label = S.objectLabel + " (" + std::to_string(doneTex.size()) + " tex) -> " + brushRule.Name;
	} else if (S.paintScope == AssignScope::FolderFinal) {
		const std::string dir = FolderOfTexture(hitPart.normDiffuse);
		if (dir.empty()) {
			SetStatus("Cannot assign top-level textures\\ folder; pick a texture inside a subfolder.", true);
			return false;
		}
		std::unordered_set<std::string> doneTex;
		for (const TargetPart& tp : S.parts) {
			if (tp.normDiffuse.compare(0, dir.size(), dir) == 0 && doneTex.insert(tp.normDiffuse).second)
				ApplyTrackedLiveTex(tp.normDiffuse, brushRule, &stroke.liveChanges);
		}
		if (doneTex.empty()) ApplyTrackedLiveTex(hitPart.normDiffuse, brushRule, &stroke.liveChanges);
		PendingRuleWrite w;
		w.kind = PendingRuleWrite::Kind::FolderRule;
		w.path = dir;
		w.className = brushRule.Name;
		S.stagedWrites.push_back(std::move(w));
		stroke.label = "folder " + dir + " -> " + brushRule.Name + " (Save to apply to entire folder)";
	} else {
		ApplyTrackedLiveTex(hitPart.normDiffuse, brushRule, &stroke.liveChanges);
		PendingRuleWrite w;
		w.kind = PendingRuleWrite::Kind::FileRule;
		w.path = hitPart.normDiffuse;
		w.className = brushRule.Name;
		S.stagedWrites.push_back(std::move(w));
		stroke.label = FileNameOf(hitPart.normDiffuse) + " -> " + brushRule.Name;
	}

	stroke.stagedCount = S.stagedWrites.size() - stroke.stagedStartIdx;
	const std::string label = stroke.label;
	S.paintUndo.push_back(std::move(stroke));
	SetStatus("Painted: " + label);
	UpdateHoverInspector(true);
	return true;
}

bool EyedropperUnderCursor() {
	NiGeometry* hitGeo = nullptr;
	NiNode* root = nullptr;
	float hitDist = 0.0f;
	if (!RaycastUnderCursor(hitGeo, root, hitDist, false)) return false;
	TargetPart hitPart;
	if (!ExtractPartFromGeometry(hitGeo, hitPart)) return false;
	SelectObjectFromHitGeometry(hitGeo, root, hitPart);
	const MaterialRules::MeshSignals sig = BuildSignalsForPart(hitPart);
	MaterialEditorBridge::RuleMatchInfo info;
	MaterialEditorBridge::QueryRuleDetailed(hitPart.normDiffuse, hitPart.hasRealMeshName ? hitPart.meshName.c_str() : nullptr, info, &sig);
	S.brushClassName = info.rule.Name.empty() ? "default" : info.rule.Name;
	SetStatus("Eyedropper: brush set to '" + S.brushClassName + "' from " + hitPart.meshName);
	return true;
}

// ---- Selection Sync & Equipped Weapon Polling --------------------------------------------------------------------------------

void SyncStateForSelectedPart() {
	if (S.selectedPartIdx < 0 || S.selectedPartIdx >= (int)S.parts.size()) return;
	const TargetPart& part = S.parts[S.selectedPartIdx];
	const std::string partKey = MaterialRules::MakeMeshKey(
		part.hasRealMeshName ? MaterialRules::NormalizeMeshName(part.meshName.c_str()) : std::string(),
		part.normDiffuse);
	if (S.loadedRmaosPath != part.normDiffuse) {
		S.rmaosParams = RmaosParams();
		AcquireBaseRmaos(part);
		S.rmaosPreviewActive = S.livePreviewPaths.count(part.normDiffuse) != 0;
	}
	if (S.loadedPartKey != partKey) {
		S.loadedPartKey = partKey;
		S.ruleDirty = false;
		const MaterialRules::MeshSignals sig = BuildSignalsForPart(part);
		MaterialEditorBridge::QueryRuleDetailed(part.normDiffuse, part.hasRealMeshName ? part.meshName.c_str() : nullptr, S.matchInfo, &sig);
		S.editRule = S.matchInfo.rule;
		S.ruleIsFile = S.matchInfo.isFileRule || S.matchInfo.isMeshRule;
		S.ruleHasOverride = S.matchInfo.hasLiveOverride;
		if (!S.editRule.Name.empty() && S.editRule.Name.compare(0, 3, "ed_") != 0) {
			// Keep brush synced when picking/inspecting if user isn't actively painting.
			if (!S.paintMode && S.brushClassName.empty()) S.brushClassName = S.editRule.Name;
		}
	}
	if (!S.userRulesLoaded) RefreshUserRulesCache();
}

void RefreshEquippedWeapon(bool force) {
	const double now = NowMs();
	if (!force && now - S.lastWeaponPollMs < 250.0) return;
	S.lastWeaponPollMs = now;
	if (!Player) {
		S.parts.clear();
		S.objectLabel.clear();
		return;
	}

	const bool inFirstPerson = Player->IsDrawnFirstPerson();
	NiAVObject* weaponRoot = nullptr;
	if (inFirstPerson) {
		if (Player->firstPersonSkinInfo && Player->firstPersonSkinInfo->WeaponNode)
			weaponRoot = Player->firstPersonSkinInfo->WeaponNode;
		if (!weaponRoot && Player->firstPersonNiNode)
			weaponRoot = Player->firstPersonNiNode->GetObjectByName("Weapon");
	} else {
		if (Player->ActorSkinInfo && Player->ActorSkinInfo->WeaponNode)
			weaponRoot = Player->ActorSkinInfo->WeaponNode;
		if (!weaponRoot && Player->GetNode())
			weaponRoot = Player->GetNode()->GetObjectByName("Weapon");
	}

	std::vector<TargetPart> nextParts;
	if (weaponRoot) CollectPartsFromRoot(weaponRoot, true, nextParts);

	const UInt32 curForm = (Player->firstPersonSkinInfo && Player->firstPersonSkinInfo->WeaponForm)
		? *(const UInt32*)((const UInt8*)Player->firstPersonSkinInfo->WeaponForm + 0xC) : 0u;

	bool changed = force || (curForm != S.lastWeaponFormId) || (nextParts.size() != S.parts.size());
	if (!changed) {
		for (size_t i = 0; i < nextParts.size(); ++i) {
			if (nextParts[i].normDiffuse != S.parts[i].normDiffuse) { changed = true; break; }
		}
	}
	if (changed) {
		std::string prevNorm = (S.selectedPartIdx >= 0 && S.selectedPartIdx < (int)S.parts.size()) ? S.parts[S.selectedPartIdx].normDiffuse : "";
		S.lastWeaponFormId = curForm;
		S.parts = std::move(nextParts);
		S.origin = TargetOrigin::EquippedWeapon;
		S.objectLabel = S.parts.empty() ? "No weapon mesh drawn (draw your weapon)" : "Equipped Weapon";
		S.selectedPartIdx = 0;
		for (int i = 0; i < (int)S.parts.size(); ++i) {
			if (S.parts[i].normDiffuse == prevNorm) { S.selectedPartIdx = i; break; }
		}
		const std::string nextNorm = (!S.parts.empty() && S.selectedPartIdx >= 0 && S.selectedPartIdx < (int)S.parts.size()) ? S.parts[S.selectedPartIdx].normDiffuse : "";
		if (prevNorm.empty() || nextNorm != prevNorm) {
			S.loadedRmaosPath.clear();
			S.loadedPartKey.clear();
		}
	}
	SyncStateForSelectedPart();
}

// ---- ImGui Controls ----------------------------------------------------------------------------------------------------------

ImU32 RuleSwatchU32(const MaterialRules::Rule& r) {
	if (r.Name.empty() || r.Name == "default") return IM_COL32(80, 80, 86, 255);
	const int cr = (int)(std::clamp(r.Tint[0], 0.0f, 1.0f) * 255.0f + 0.5f);
	const int cg = (int)(std::clamp(r.Tint[1], 0.0f, 1.0f) * 255.0f + 0.5f);
	const int cb = (int)(std::clamp(r.Tint[2], 0.0f, 1.0f) * 255.0f + 0.5f);
	return IM_COL32(cr, cg, cb, 255);
}

ImVec4 RuleSwatchVec4(const MaterialRules::Rule& r) {
	if (r.Name.empty() || r.Name == "default") return ImVec4(0.32f, 0.32f, 0.35f, 1.0f);
	return ImVec4(std::clamp(r.Tint[0], 0.0f, 1.0f), std::clamp(r.Tint[1], 0.0f, 1.0f), std::clamp(r.Tint[2], 0.0f, 1.0f), 1.0f);
}

void DrawColorSwatchInline(ImU32 col, float size = 12.0f) {
	const ImVec2 p = ImGui::GetCursorScreenPos();
	const float yOff = (ImGui::GetTextLineHeight() - size) * 0.5f;
	ImGui::Dummy(ImVec2(size, ImGui::GetTextLineHeight()));
	ImDrawList* dl = ImGui::GetWindowDrawList();
	if (dl) {
		dl->AddRectFilled(ImVec2(p.x, p.y + yOff), ImVec2(p.x + size, p.y + yOff + size), col, 2.0f);
		dl->AddRect(ImVec2(p.x, p.y + yOff), ImVec2(p.x + size, p.y + yOff + size), IM_COL32(25, 25, 25, 220), 2.0f);
	}
}

const std::vector<MaterialRules::Rule>& CachedMaterialClasses() {
	const uint32_t rev = MaterialRules::MaterialRevision();
	if (S.classesRevision != rev || S.cachedClasses.empty()) {
		S.classesRevision = rev;
		S.cachedClasses = MaterialEditorBridge::ListMaterialClasses();
	}
	return S.cachedClasses;
}

const MaterialRules::Rule* FindCachedClassRule(const std::string& name) {
	const auto& classes = CachedMaterialClasses();
	for (const auto& c : classes) {
		if (_stricmp(c.Name.c_str(), name.c_str()) == 0) return &c;
	}
	return nullptr;
}

bool DrawClassCombo(const char* comboId, std::string& selectedClass, float width) {
	const std::vector<MaterialRules::Rule>& classes = CachedMaterialClasses();
	const MaterialRules::Rule* curPtr = FindCachedClassRule(selectedClass);
	MaterialRules::Rule fallbackRule;
	if (!curPtr) fallbackRule.Name = selectedClass.empty() ? "default" : selectedClass;
	const MaterialRules::Rule& curRule = curPtr ? *curPtr : fallbackRule;

	bool changed = false;
	DrawColorSwatchInline(RuleSwatchU32(curRule), 13.0f);
	ImGui::SameLine(0.0f, 6.0f);
	if (width != 0.0f) ImGui::SetNextItemWidth(width);
	const char* preview = curRule.Name.empty() ? "default" : curRule.Name.c_str();
	if (ImGui::BeginCombo(comboId, preview, ImGuiComboFlags_HeightLarge)) {
		ImGui::SetNextItemWidth(-1.0f);
		ImGui::InputTextWithHint("##cls_flt", "Filter classes...", S.classFilter, sizeof(S.classFilter));
		ImGui::Separator();

		for (size_t i = 0; i < classes.size(); ++i) {
			const MaterialRules::Rule& c = classes[i];
			if (c.Name.compare(0, 3, "ed_") == 0) continue; // hide auto-hashed one-offs from class picker
			if (S.classFilter[0] && !ContainsNoCase(c.Name.c_str(), S.classFilter)) continue;

			const bool isSel = (ToLower(selectedClass) == ToLower(c.Name));
			ImGui::PushID((int)i);
			DrawColorSwatchInline(RuleSwatchU32(c), 11.0f);
			ImGui::SameLine(0.0f, 6.0f);
			if (ImGui::Selectable(c.Name.c_str(), isSel)) {
				selectedClass = c.Name;
				changed = true;
			}
			if (ImGui::IsItemHovered()) {
				static const char* const kM[] = { "guess", "mask", "full", "off" };
				const char* ms = (c.Metal >= 0 && c.Metal <= 3) ? kM[c.Metal] : "guess";
				if (c.Name == "default") {
					ImGui::SetTooltip("default: no material rule (vanilla / global fallback)");
				} else if (c.RoughMin >= 0.0f) {
					ImGui::SetTooltip("%s: metal=%s (%.2f)  rough=%.2f-%.2f  refl=%.2f%s",
						c.Name.c_str(), ms, c.Strength, c.RoughMin, c.RoughMax, c.Reflections,
						c.ReplaceAuthored ? "  authored=replace" : "");
				} else {
					ImGui::SetTooltip("%s: metal=%s (%.2f)  rough=global  refl=%.2f",
						c.Name.c_str(), ms, c.Strength, c.Reflections);
				}
			}
			if (isSel) ImGui::SetItemDefaultFocus();
			ImGui::PopID();
		}
		ImGui::EndCombo();
	}
	return changed;
}

void EnterPaintMode() {
	S.useEquippedWeapon = false;
	S.picking = false;
	S.paintMode = true;
	S.pickSkipFrames = 2;
	S.menuHiddenForPick = true;
	S.hover.valid = false;
	S.lastHoverGeo = nullptr;
	S.lastHoverMs = 0.0;
	S.lastHoverMouseX = -1.0f;
	S.lastHoverMouseY = -1.0f;
	S.prevKeyV = (GetAsyncKeyState('V') & 0x8000) != 0;
	S.prevKeyZ = (GetAsyncKeyState('Z') & 0x8000) != 0;
	S.prevKeyEsc = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
	if (S.autoDebugViewOnPaint) {
		S.debugViewBeforePaint = IsMaterialDebugViewOn();
		S.paintRestoresDebugView = !S.debugViewBeforePaint;
		if (!S.debugViewBeforePaint) SetMaterialDebugView(true);
	} else {
		S.paintRestoresDebugView = false;
	}
}

void ExitPaintMode() {
	S.paintMode = false;
	S.menuHiddenForPick = false;
	S.hover.valid = false;
	if (S.paintRestoresDebugView) {
		SetMaterialDebugView(S.debugViewBeforePaint);
		S.paintRestoresDebugView = false;
	}
	if (!S.stagedWrites.empty()) {
		char msg[160];
		snprintf(msg, sizeof(msg), "Paint Mode closed - %zu staged change%s still live (Save or Discard in Material Rules tab)",
			S.stagedWrites.size(), S.stagedWrites.size() == 1 ? "" : "s");
		SetStatus(msg, false, 8000.0);
	}
	S.loadedPartKey.clear();
}

void ApplyRuleToTargets(const MaterialRules::Rule& rule) {
	if (!S.ruleLivePreview) return;
	if (S.assignScope == AssignScope::MeshTexture && S.selectedPartIdx >= 0 && S.selectedPartIdx < (int)S.parts.size()) {
		const TargetPart& tp = S.parts[S.selectedPartIdx];
		if (tp.hasRealMeshName) {
			ApplyTrackedLiveMesh(tp.meshName, tp.normDiffuse, rule, nullptr);
		} else {
			ApplyTrackedLiveTex(tp.normDiffuse, rule, nullptr);
		}
	} else if (S.assignScope == AssignScope::AllObjectParts || S.applyAllParts) {
		std::unordered_set<std::string> done;
		for (const TargetPart& tp : S.parts) {
			if (done.insert(tp.normDiffuse).second)
				ApplyTrackedLiveTex(tp.normDiffuse, rule, nullptr);
		}
	} else if (S.selectedPartIdx >= 0 && S.selectedPartIdx < (int)S.parts.size()) {
		ApplyTrackedLiveTex(S.parts[S.selectedPartIdx].normDiffuse, rule, nullptr);
	}
	S.ruleHasOverride = true;
}

void DrawOverwriteConfirmationModal() {
	if (S.modal.openRequested) {
		ImGui::OpenPopup("Confirm Overwrite##mat_ed_overwrite");
		S.modal.openRequested = false;
	}
	if (const ImGuiViewport* vp = ImGui::GetMainViewport()) {
		ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
	}
	ImGui::SetNextWindowSize(ImVec2(480.0f, 0.0f), ImGuiCond_Appearing);
	if (!ImGui::BeginPopupModal("Confirm Overwrite##mat_ed_overwrite", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;

	if (S.modal.isRuleSave) {
		ImGui::TextWrapped("An explicit material rule for this texture already exists in:");
		ImGui::TextColored(ImVec4(0.95f, 0.80f, 0.35f, 1.0f), "%s", S.modal.targetPath.c_str());
		ImGui::Spacing();
		ImGui::TextWrapped("Texture: %s", S.modal.pendingNormPath.c_str());
		ImGui::Spacing();
		ImGui::TextWrapped("Do you want to overwrite the existing rule?");
	} else if (S.modal.hasLooseFileOnDisk) {
		ImGui::TextWrapped("An _rmaos texture file already exists on disk:");
		ImGui::TextColored(ImVec4(0.95f, 0.80f, 0.35f, 1.0f), "%s", S.modal.targetPath.c_str());
		ImGui::Spacing();
		ImGui::TextWrapped("Do you want to overwrite this existing map?");
	} else {
		ImGui::TextWrapped("A BSA archive already contains an _rmaos sidecar for this texture:");
		ImGui::TextColored(ImVec4(0.95f, 0.80f, 0.35f, 1.0f), "%s", S.modal.targetPath.c_str());
		ImGui::Spacing();
		ImGui::TextWrapped("Saving a loose file here will override the BSA map (the BSA itself is untouched). Proceed?");
	}

	ImGui::Spacing();
	ImGui::Separator();
	ImGui::Spacing();

	if (ImGui::Button("Overwrite", ImVec2(120.0f, 0.0f))) {
		WriteRmaosToDiskAndHotReload(S.modal.pendingNormPath, S.modal.targetPath, S.modal.pendingRmaosParams, false);
		ImGui::CloseCurrentPopup();
	}
	if (S.modal.hasLooseFileOnDisk) {
		ImGui::SameLine();
		if (ImGui::Button("Backup (.bak) & Overwrite", ImVec2(190.0f, 0.0f))) {
			WriteRmaosToDiskAndHotReload(S.modal.pendingNormPath, S.modal.targetPath, S.modal.pendingRmaosParams, true);
			ImGui::CloseCurrentPopup();
		}
	}
	ImGui::SameLine();
	if (ImGui::Button("Cancel", ImVec2(100.0f, 0.0f))) {
		ImGui::CloseCurrentPopup();
	}
	ImGui::EndPopup();
}

void DrawRmaosTunerTab(const TargetPart& part) {
	if (TheShaderManager && TheShaderManager->Shaders.PBR) {
		PBRShaders* pbr = TheShaderManager->Shaders.PBR;
		if (!MaterialEditorBridge::IsRmaosCompiled()) {
			ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.3f, 1.0f), "[Shaders.PBR.Rmaos] Enabled is off at startup (compile needed for shaders to sample _rmaos maps).");
		} else if (!pbr->RmaosSettings.On) {
			ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.25f, 1.0f), "RMAOS map sampling is currently switched OFF.");
			ImGui::SameLine();
			if (ImGui::SmallButton("Enable RMAOS Maps")) {
				TheSettingManager->SetSetting("Shaders.PBR.Rmaos", "On", true);
				TheSettingManager->LoadSettings();
			}
		}
		if (!pbr->RmaosSettings.MetalFromMap) {
			ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.25f, 1.0f), "MetalFromMap is OFF (metalness channel ignored until enabled).");
			ImGui::SameLine();
			if (ImGui::SmallButton("Enable MetalFromMap")) {
				TheSettingManager->SetSetting("Shaders.PBR.Rmaos", "MetalFromMap", true);
				TheSettingManager->LoadSettings();
			}
		}
	}

	ImGui::TextDisabled("Source: %s", S.baseFull.valid() ? S.baseFull.sourceDesc.c_str() : "unavailable");
	ImGui::TextDisabled("Target file: %s (%ux%u)",
		S.rmaosStatus.canonicalSaveFile.c_str(), S.baseFull.width, S.baseFull.height);

	// Presets
	ImGui::Spacing();
	ImGui::TextUnformatted("Quick Presets:");
	auto applyPreset = [&](float rScale, float rBias, float rMin, float rMax, float mScale, float mBias, float ao, bool uniform) {
		S.rmaosParams.uniformOverride = uniform;
		S.rmaosParams.roughScale = rScale;
		S.rmaosParams.roughBias = rBias;
		S.rmaosParams.roughMin = rMin;
		S.rmaosParams.roughMax = rMax;
		S.rmaosParams.metalScale = mScale;
		S.rmaosParams.metalBias = mBias;
		S.rmaosParams.aoStrength = ao;
		UpdateLiveRmaosPreview(part.normDiffuse);
	};
	if (ImGui::SmallButton("Reset"))       applyPreset(1.0f, 0.0f, 0.02f, 1.0f, 1.0f, 0.0f, 1.0f, false);
	ImGui::SameLine();
	if (ImGui::SmallButton("Chrome"))      applyPreset(0.35f, -0.25f, 0.03f, 0.22f, 0.0f, 1.0f, 1.0f, false);
	ImGui::SameLine();
	if (ImGui::SmallButton("Blued Steel")) applyPreset(0.65f, -0.10f, 0.14f, 0.48f, 0.5f, 0.55f, 1.0f, false);
	ImGui::SameLine();
	if (ImGui::SmallButton("Gunmetal"))    applyPreset(0.85f, 0.0f, 0.20f, 0.65f, 0.7f, 0.30f, 1.0f, false);
	ImGui::SameLine();
	if (ImGui::SmallButton("Painted"))     applyPreset(0.90f, 0.05f, 0.22f, 0.72f, 0.2f, 0.05f, 1.0f, false);
	ImGui::SameLine();
	if (ImGui::SmallButton("Matte Wood"))  applyPreset(1.15f, 0.18f, 0.45f, 0.95f, 0.0f, 0.0f, 1.0f, false);

	if (!S.editRule.Name.empty() && S.editRule.Name != "default") {
		char seedBtn[96];
		snprintf(seedBtn, sizeof(seedBtn), "Seed from Class (%s)##rm_seed", S.editRule.Name.c_str());
		if (ImGui::SmallButton(seedBtn)) {
			const float rMin = (S.editRule.RoughMin >= 0.0f) ? S.editRule.RoughMin : 0.20f;
			const float rMax = (S.editRule.RoughMax >= 0.0f) ? S.editRule.RoughMax : 0.85f;
			float mScale = 0.0f, mBias = 0.0f;
			if (S.editRule.Metal == MaterialRules::MetalFull) {
				mScale = 0.0f;
				mBias = std::clamp(S.editRule.Strength, 0.0f, 1.0f);
			} else if (S.editRule.Metal == MaterialRules::MetalMask || S.editRule.Metal == MaterialRules::MetalGuess) {
				mScale = std::clamp(S.editRule.Strength, 0.0f, 1.0f);
				mBias = 0.0f;
			}
			applyPreset(1.0f, 0.0f, rMin, rMax, mScale, mBias, 1.0f, false);
			SetStatus("Seeded _rmaos grading from class '" + S.editRule.Name + "'");
		}
	}

	ImGui::Spacing();
	bool changed = false;
	changed |= ImGui::Checkbox("Uniform flat override (ignore base pixel detail)##rm_uni", &S.rmaosParams.uniformOverride);

	if (S.rmaosParams.uniformOverride) {
		if (S.rmaosParams.roughBias < 0.02f) S.rmaosParams.roughBias = 0.35f;
		changed |= ImGui::SliderFloat("Roughness##rm_ub", &S.rmaosParams.roughBias, 0.02f, 1.00f, "%.2f");
		changed |= ImGui::SliderFloat("Metalness##rm_mb", &S.rmaosParams.metalBias, 0.00f, 1.00f, "%.2f");
	} else {
		changed |= ImGui::SliderFloat("Roughness Scale##rm_rs", &S.rmaosParams.roughScale, 0.00f, 2.50f, "%.2f");
		changed |= ImGui::SliderFloat("Roughness Bias##rm_rb",  &S.rmaosParams.roughBias, -1.00f, 1.00f, "%+.2f");
		changed |= ImGui::SliderFloat("Roughness Min##rm_rmn",  &S.rmaosParams.roughMin, 0.02f, 1.00f, "%.2f");
		changed |= ImGui::SliderFloat("Roughness Max##rm_rmx",  &S.rmaosParams.roughMax, 0.02f, 1.00f, "%.2f");
		if (S.rmaosParams.roughMin > S.rmaosParams.roughMax) S.rmaosParams.roughMax = S.rmaosParams.roughMin;
		changed |= ImGui::SliderFloat("Metalness Scale##rm_ms", &S.rmaosParams.metalScale, 0.00f, 2.50f, "%.2f");
		changed |= ImGui::SliderFloat("Metalness Bias##rm_mb2", &S.rmaosParams.metalBias, -1.00f, 1.00f, "%+.2f");
	}
	changed |= ImGui::SliderFloat("AO Strength##rm_ao",       &S.rmaosParams.aoStrength, 0.00f, 2.00f, "%.2f");
	changed |= ImGui::SliderFloat("Specular Scale (F0)##rm_sp", &S.rmaosParams.specF0Scale, 0.00f, 1.00f, "%.2f");

	if (changed) {
		UpdateLiveRmaosPreview(part.normDiffuse);
	}

	ImGui::Spacing();
	const char* fmts[] = { "DXT5 / BC3 (Compressed + Mips)", "RGBA8 (Uncompressed + Mips)" };
	const char* ress[] = { "Native Source Resolution", "Cap 1024", "Cap 512", "Cap 256" };
	ImGui::SetNextItemWidth(220.0f);
	ImGui::Combo("DDS Format##rm_fmt", &S.rmaosParams.saveFormat, fmts, IM_ARRAYSIZE(fmts));
	ImGui::SameLine();
	ImGui::SetNextItemWidth(160.0f);
	ImGui::Combo("##rm_res", &S.rmaosParams.saveRes, ress, IM_ARRAYSIZE(ress));

	ImGui::Spacing();
	if (ImGui::Button("Preview Live##rm_prev")) {
		UpdateLiveRmaosPreview(part.normDiffuse);
	}
	ImGui::SameLine();
	if (ImGui::Button("Revert Preview##rm_rev")) {
		MaterialEditorBridge::ClearLiveRmaosPreview(part.normDiffuse);
		ReleasePreviewGpuFor(part.normDiffuse);
		S.livePreviewPaths.erase(part.normDiffuse);
		S.rmaosPreviewActive = false;
		SetStatus("Reverted live _rmaos preview.");
	}
	ImGui::SameLine();
	if (ImGui::Button("Save _rmaos.dds to Disk##rm_save")) {
		const std::string targetPath = S.rmaosStatus.canonicalSaveFile;
		if (targetPath.empty()) {
			SetStatus("Cannot resolve save path for " + part.normDiffuse, true);
		} else {
			const bool looseExists = FileExists(ResolveGamePath(targetPath));
			const bool bsaExists = S.rmaosStatus.hasBsa;
			if (looseExists || bsaExists) {
				S.modal = ModalState();
				S.modal.openRequested = true;
				S.modal.isRuleSave = false;
				S.modal.targetPath = targetPath;
				S.modal.hasLooseFileOnDisk = looseExists;
				S.modal.hasBsaOnly = !looseExists && bsaExists;
				S.modal.pendingNormPath = part.normDiffuse;
				S.modal.pendingRmaosParams = S.rmaosParams;
			} else {
				WriteRmaosToDiskAndHotReload(part.normDiffuse, targetPath, S.rmaosParams, false);
			}
		}
	}
}

std::string SanitizeOverrideFilename(const char* raw) {
	if (!raw) return {};
	std::string out;
	for (const char* p = raw; *p && out.size() < 56; ++p) {
		const unsigned char c = (unsigned char)*p;
		if (isalnum(c) || c == '_' || c == '-' || c == '.') out.push_back((char)c);
		else if (c == ' ') out.push_back('_');
	}
	while (!out.empty() && (out.front() == '.' || out.front() == '_')) out.erase(out.begin());
	if (out.size() >= 4 && _stricmp(out.c_str() + out.size() - 4, ".txt") == 0) out.resize(out.size() - 4);
	while (!out.empty() && out.back() == '.') out.pop_back();
	if (out.empty()) return {};
	return out + ".txt";
}

bool ExportUserRulesToOverrideFile(const char* rawName) {
	const std::string fn = SanitizeOverrideFilename(rawName);
	if (fn.empty()) {
		SetStatus("Enter a valid override filename (letters, digits, _ or -).", true);
		return false;
	}
	if (_stricmp(fn.c_str(), "VegasShaders.materials.txt") == 0 ||
	    _stricmp(fn.c_str(), "VegasShaders.materials.user.txt") == 0) {
		SetStatus("Reserved filename; pick a mod-specific name like MyMod_Materials.", true);
		return false;
	}
	const std::string userPath = MaterialEditorBridge::UserMaterialsFilePath();
	std::ifstream in(userPath, std::ios::binary);
	if (!in) {
		SetStatus("No saved rules in VegasShaders.materials.user.txt to export (click Save All first).", true);
		return false;
	}
	std::stringstream ss;
	ss << in.rdbuf();
	const std::string content = ss.str();
	if (content.empty()) {
		SetStatus("VegasShaders.materials.user.txt is empty.", true);
		return false;
	}
	const std::string dir = MaterialEditorBridge::OverridesDirPath();
	std::error_code ec;
	std::filesystem::create_directories(dir, ec);
	const std::string outPath = dir + fn;
	if (!WriteBytesAtomic(outPath, content.data(), content.size())) {
		SetStatus("Failed to write override file: " + outPath, true);
		return false;
	}
	MaterialEditorBridge::ReloadMaterialRulesFromDisk();
	S.overrideFilesRevision = 0u;
	S.loadedPartKey.clear();
	SetStatus("Exported override file: Data\\VegasShaders\\Overrides\\" + fn);
	return true;
}

void DrawLoadedOverridesSection() {
	const uint32_t rev = MaterialRules::MaterialRevision();
	if (S.overrideFilesRevision != rev) {
		S.overrideFilesRevision = rev;
		S.loadedOverrideFiles = MaterialEditorBridge::ListLoadedOverrideFiles();
	}
	char hdr[112];
	snprintf(hdr, sizeof(hdr), "Loaded Override Files (%zu) - Data\\VegasShaders\\Overrides###mr_ovrmgr", S.loadedOverrideFiles.size());
	const bool openOvr = ImGui::CollapsingHeader(hdr);
	ImGuiManager::StudioRecordWidget("Loaded Override Files", "subheader");
	if (!openOvr) return;

	ImGui::PushTextWrapPos(0.0f);
	ImGui::TextDisabled("Folder: %s (load order: A -> Z; user.txt wins last)", MaterialEditorBridge::OverridesDirPath().c_str());
	ImGui::PopTextWrapPos();
	if (ImGui::SmallButton("Reload All##ovr_rel")) {
		MaterialEditorBridge::ReloadMaterialRulesFromDisk();
		RefreshUserRulesCache();
		S.overrideFilesRevision = 0u;
		S.loadedPartKey.clear();
		SetStatus("Reloaded base rules + Overrides\\*.txt + user overrides.");
	}
	ImGuiManager::StudioRecordWidget("Reload All", "button");

	if (S.loadedOverrideFiles.empty()) {
		ImGui::TextDisabled("No *.txt override files found in Data\\VegasShaders\\Overrides\\ or <game>\\VegasShaders\\Overrides\\.");
	} else {
		const float tableH = (std::min)(165.0f, 30.0f + (float)S.loadedOverrideFiles.size() * 22.0f);
		if (ImGui::BeginTable("##ovr_files_tbl", 4,
			ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp,
			ImVec2(0.0f, tableH))) {
			ImGui::TableSetupScrollFreeze(0, 1);
			ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 24.0f);
			ImGui::TableSetupColumn("File (A -> Z)", ImGuiTableColumnFlags_WidthStretch, 1.0f);
			ImGui::TableSetupColumn("Rules", ImGuiTableColumnFlags_WidthFixed, 48.0f);
			ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed, 76.0f);
			ImGui::TableHeadersRow();
			for (size_t i = 0; i < S.loadedOverrideFiles.size(); ++i) {
				const auto& f = S.loadedOverrideFiles[i];
				ImGui::TableNextRow();
				ImGui::TableSetColumnIndex(0);
				ImGui::Text("%zu", i + 1);
				ImGui::TableSetColumnIndex(1);
				ImGui::TextUnformatted(f.label.c_str());
				if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", f.fullPath.c_str());
				ImGui::TableSetColumnIndex(2);
				ImGui::Text("%d", f.ruleCount);
				ImGui::TableSetColumnIndex(3);
				if (f.errorCount > 0) ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.3f, 1.0f), "%d warn", f.errorCount);
				else ImGui::TextColored(ImVec4(0.45f, 0.9f, 0.55f, 1.0f), "OK");
			}
			ImGui::EndTable();
		}
	}

	ImGui::Spacing();
	ImGui::PushTextWrapPos(0.0f);
	ImGui::TextDisabled("Mod author export (copies Saved User Overrides to Data\\VegasShaders\\Overrides\\<name>.txt):");
	ImGui::PopTextWrapPos();
	ImGui::SetNextItemWidth(200.0f);
	ImGui::InputTextWithHint("##ovr_exp_name", "MyMod_Materials", S.exportOverrideName, sizeof(S.exportOverrideName));
	ImGui::SameLine();
	if (ImGui::SmallButton("Export to Overrides\\##ovr_exp_btn")) {
		ExportUserRulesToOverrideFile(S.exportOverrideName);
	}
	ImGuiManager::StudioRecordWidget("Export to Overrides\\", "button");
}

void DrawManagedUserRulesSection() {
	if (!S.userRulesLoaded) RefreshUserRulesCache();
	char hdr[96];
	snprintf(hdr, sizeof(hdr), "Saved User Overrides (%zu) - VegasShaders.materials.user.txt###mr_usermgr", S.userRules.size());
	if (!ImGui::CollapsingHeader(hdr)) return;

	ImGui::TextDisabled("File: %s", MaterialEditorBridge::UserMaterialsFilePath().c_str());
	ImGui::SetNextItemWidth(220.0f);
	ImGui::InputTextWithHint("##usr_flt", "Filter overrides...", S.userRuleFilter, sizeof(S.userRuleFilter));
	ImGui::SameLine();
	if (ImGui::SmallButton("Reload from Disk##usr_rel")) {
		MaterialEditorBridge::ReloadMaterialRulesFromDisk();
		RefreshUserRulesCache();
		S.loadedPartKey.clear();
		SetStatus("Reloaded VegasShaders.materials.txt + user overrides from disk.");
	}

	if (S.userRules.empty()) {
		ImGui::TextDisabled("No user material overrides saved yet.");
		return;
	}

	int deleteLine = -1;
	const float tableH = (std::min)(210.0f, 30.0f + (float)S.userRules.size() * 23.0f);
	if (ImGui::BeginTable("##usr_rules_tbl", 4,
		ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp,
		ImVec2(0.0f, tableH))) {
		ImGui::TableSetupScrollFreeze(0, 1);
		ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, 52.0f);
		ImGui::TableSetupColumn("Target", ImGuiTableColumnFlags_WidthStretch, 1.0f);
		ImGui::TableSetupColumn("Class", ImGuiTableColumnFlags_WidthFixed, 105.0f);
		ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 28.0f);
		ImGui::TableHeadersRow();

		for (size_t i = 0; i < S.userRules.size(); ++i) {
			const UserRuleEntry& e = S.userRules[i];
			if (S.userRuleFilter[0] &&
				!ContainsNoCase(e.kind.c_str(), S.userRuleFilter) &&
				!ContainsNoCase(e.target.c_str(), S.userRuleFilter) &&
				!ContainsNoCase(e.className.c_str(), S.userRuleFilter)) {
				continue;
			}
			ImGui::TableNextRow();
			ImGui::PushID((int)i);
			ImGui::TableSetColumnIndex(0);
			ImGui::TextUnformatted(e.kind.c_str());
			ImGui::TableSetColumnIndex(1);
			ImGui::TextUnformatted(e.target.c_str());
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", e.rawLine.c_str());
			ImGui::TableSetColumnIndex(2);
			if (e.kind != "class") {
				MaterialRules::Rule cr;
				if (MaterialEditorBridge::FindClassRule(e.className, cr)) {
					DrawColorSwatchInline(RuleSwatchU32(cr), 10.0f);
					ImGui::SameLine(0.0f, 4.0f);
				}
			}
			ImGui::TextUnformatted(e.className.c_str());
			ImGui::TableSetColumnIndex(3);
			if (ImGui::SmallButton("X")) deleteLine = e.lineIdx;
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("Remove this rule and reload");
			ImGui::PopID();
		}
		ImGui::EndTable();
	}
	if (deleteLine >= 0) {
		DeleteUserRuleLine(deleteLine);
	}
}

void DrawMaterialRulesTab(const TargetPart& part) {
	if (TheShaderManager && TheShaderManager->Shaders.PBR && !TheShaderManager->Shaders.PBR->MaterialRulesSettings.Enabled) {
		ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.25f, 1.0f), "[Shaders.PBR.MaterialRules] Enabled is OFF.");
		ImGui::SameLine();
		if (ImGui::SmallButton("Enable Material Rules")) {
			TheSettingManager->SetSetting("Shaders.PBR.MaterialRules", "Enabled", true);
			TheSettingManager->LoadSettings();
		}
	}

	// 1. Active surface status + match trace + _rmaos override warning
	DrawColorSwatchInline(RuleSwatchU32(S.editRule), 13.0f);
	ImGui::SameLine(0.0f, 6.0f);
	ImGui::Text("Active class: %s", S.editRule.Name.empty() ? "default" : S.editRule.Name.c_str());
	ImGui::SameLine();
	ImGui::TextDisabled("(%s)", S.matchInfo.matchDesc.empty() ? "unknown" : S.matchInfo.matchDesc.c_str());

	if (S.rmaosStatus.hasLoose || S.rmaosStatus.hasBsa) {
		ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.28f, 1.0f),
			"Note: _rmaos.dds is active (%s) and overrides MaterialRules rough/metal when RMAOS is on.",
			FileNameOf(S.rmaosStatus.activeFile).c_str());
		ImGui::SameLine();
		if (ImGui::SmallButton("Open _rmaos Tab")) S.requestSelectRmaosTab = true;
	}

	// Staged Paint Mode changes banner
	if (!S.stagedWrites.empty()) {
		ImGui::Spacing();
		ImGui::TextColored(ImVec4(0.45f, 0.88f, 1.0f, 1.0f), "%zu staged assignment%s live in viewport:",
			S.stagedWrites.size(), S.stagedWrites.size() == 1 ? "" : "s");
		ImGui::SameLine();
		if (ImGui::SmallButton("Save All##mr_st_save")) SaveAllStagedWrites();
		ImGui::SameLine();
		if (!S.paintUndo.empty()) {
			if (ImGui::SmallButton("Undo##mr_st_undo")) UndoLastPaintStroke();
			ImGui::SameLine();
		}
		if (ImGui::SmallButton("Discard All##mr_st_disc")) {
			ClearAllTrackedLiveRules();
			SetStatus("Discarded all staged live assignments.");
		}
	}

	// 2. Quick Assign Existing Material Class
	ImGui::Spacing();
	ImGui::Separator();
	ImGui::TextUnformatted("Assign Material Class (update-safe: saves to VegasShaders.materials.user.txt):");

	if (S.brushClassName.empty()) S.brushClassName = "metal";
	ImGui::TextUnformatted("Class:");
	ImGui::SameLine();
	DrawClassCombo("##mr_assign_cls", S.brushClassName, 190.0f);

	static const char* const kScopes[] = {
		"This Texture (file)",
		"All Parts of Object (files)",
		"This Texture's Folder (folder final)",
		"This Mesh + Texture Only (mesh)"
	};
	int scopeIdx = (int)S.assignScope;
	ImGui::SameLine();
	ImGui::SetNextItemWidth(220.0f);
	if (ImGui::Combo("##mr_scope", &scopeIdx, kScopes, IM_ARRAYSIZE(kScopes))) {
		S.assignScope = (AssignScope)scopeIdx;
	}

	// Preview line showing exact target that will be written
	const std::string folderPrefix = FolderOfTexture(part.normDiffuse);
	if (S.assignScope == AssignScope::Texture) {
		ImGui::TextDisabled("Rule: file %s %s", MaterialRules::QuoteToken(part.normDiffuse).c_str(), S.brushClassName.c_str());
	} else if (S.assignScope == AssignScope::AllObjectParts) {
		std::unordered_set<std::string> uniq;
		for (const TargetPart& tp : S.parts) uniq.insert(tp.normDiffuse);
		ImGui::TextDisabled("Rule: %zu unique texture%s on %s -> %s", uniq.size(), uniq.size() == 1 ? "" : "s", S.objectLabel.c_str(), S.brushClassName.c_str());
	} else if (S.assignScope == AssignScope::FolderFinal) {
		if (folderPrefix.empty()) ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.35f, 1.0f), "Texture is in root textures\\; select a subfolder texture for folder scope.");
		else ImGui::TextDisabled("Rule: folder %s %s final", MaterialRules::QuoteToken(folderPrefix).c_str(), S.brushClassName.c_str());
	} else if (S.assignScope == AssignScope::MeshTexture) {
		if (!part.hasRealMeshName) ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.25f, 1.0f), "Mesh has no NIF node name; will fall back to texture rule.");
		else ImGui::TextDisabled("Rule: mesh %s %s %s", MaterialRules::QuoteToken(part.meshName).c_str(), MaterialRules::QuoteToken(part.normDiffuse).c_str(), S.brushClassName.c_str());
	}

	if (ImGui::Button("Preview Class Live##mr_prev_cls")) {
		MaterialRules::Rule clsRule;
		if (MaterialEditorBridge::FindClassRule(S.brushClassName, clsRule)) {
			S.editRule = clsRule;
			const bool wasLive = S.ruleLivePreview;
			S.ruleLivePreview = true;
			ApplyRuleToTargets(clsRule);
			S.ruleLivePreview = wasLive;
			S.loadedPartKey.clear();
			SetStatus("Live preview: " + clsRule.Name);
		}
	}
	ImGui::SameLine();
	if (ImGui::Button("Assign & Save##mr_assign_save")) {
		MaterialRules::Rule clsRule;
		if (!MaterialEditorBridge::FindClassRule(S.brushClassName, clsRule)) {
			SetStatus("Unknown class: " + S.brushClassName, true);
		} else {
			std::vector<PendingRuleWrite> batch;
			if (S.assignScope == AssignScope::Texture) {
				batch.push_back({ PendingRuleWrite::Kind::FileRule, {}, part.normDiffuse, clsRule.Name, {} });
			} else if (S.assignScope == AssignScope::AllObjectParts) {
				std::unordered_set<std::string> uniq;
				for (const TargetPart& tp : S.parts) {
					if (uniq.insert(tp.normDiffuse).second)
						batch.push_back({ PendingRuleWrite::Kind::FileRule, {}, tp.normDiffuse, clsRule.Name, {} });
				}
			} else if (S.assignScope == AssignScope::FolderFinal) {
				if (folderPrefix.empty()) {
					SetStatus("Cannot assign top-level textures\\ folder.", true);
				} else {
					batch.push_back({ PendingRuleWrite::Kind::FolderRule, {}, folderPrefix, clsRule.Name, {} });
				}
			} else if (S.assignScope == AssignScope::MeshTexture) {
				if (part.hasRealMeshName)
					batch.push_back({ PendingRuleWrite::Kind::MeshRule, part.meshName, part.normDiffuse, clsRule.Name, {} });
				else
					batch.push_back({ PendingRuleWrite::Kind::FileRule, {}, part.normDiffuse, clsRule.Name, {} });
			}
			if (!batch.empty() && UpsertUserRulesBatch(batch, true)) {
				SetStatus("Assigned '" + clsRule.Name + "' and saved to VegasShaders.materials.user.txt");
			}
		}
	}
	ImGui::SameLine();
	if (ImGui::Button("Revert Live Previews##mr_rev")) {
		ClearAllTrackedLiveRules();
		SyncStateForSelectedPart();
		SetStatus("Reverted live material previews.");
	}

	// 3. Fine-Tune / Create Custom Class (collapsible so quick assignment stays uncluttered)
	ImGui::Spacing();
	if (ImGui::CollapsingHeader("Custom Material Sliders / Create Named Class###mr_custom")) {
		bool changed = false;
		if (ImGui::Checkbox("Live Preview in Viewport##mr_live", &S.ruleLivePreview)) {
			if (!S.ruleLivePreview) {
				ClearAllTrackedLiveRules();
			} else {
				ApplyRuleToTargets(S.editRule);
			}
		}

		ImGui::SetNextItemWidth(200.0f);
		ImGui::InputTextWithHint("Custom Class Name##mr_cname", "blank = auto ed_<hash>", S.customClassName, sizeof(S.customClassName));

		static const char* const kMetalItems[] = { "guess (colour/env)", "mask (_m / guess)", "full (always metal)", "off (never metal)" };
		int metalIdx = (int)S.editRule.Metal;
		if (ImGui::Combo("Metal Mode##mr_metal", &metalIdx, kMetalItems, IM_ARRAYSIZE(kMetalItems))) {
			S.editRule.Metal = (MaterialRules::Metal)metalIdx;
			changed = true;
		}
		if (S.editRule.Metal != MaterialRules::MetalOff) {
			changed |= ImGui::SliderFloat("Metal Strength##mr_str", &S.editRule.Strength, 0.0f, 1.0f, "%.2f");
		}

		bool hasRough = (S.editRule.RoughMin >= 0.0f && S.editRule.RoughMax >= 0.0f);
		if (ImGui::Checkbox("Override Roughness Range##mr_hr", &hasRough)) {
			if (hasRough) { S.editRule.RoughMin = 0.25f; S.editRule.RoughMax = 0.55f; }
			else          { S.editRule.RoughMin = -1.0f; S.editRule.RoughMax = -1.0f; }
			changed = true;
		}
		if (hasRough) {
			changed |= ImGui::SliderFloat("Roughness Min##mr_rmin", &S.editRule.RoughMin, 0.02f, 1.00f, "%.2f");
			changed |= ImGui::SliderFloat("Roughness Max##mr_rmax", &S.editRule.RoughMax, 0.02f, 1.00f, "%.2f");
			if (S.editRule.RoughMin > S.editRule.RoughMax) S.editRule.RoughMax = S.editRule.RoughMin;
		}

		changed |= ImGui::SliderFloat("Reflections##mr_refl", &S.editRule.Reflections, 0.00f, 2.00f, "%.2f");

		int authoredIdx = S.editRule.ReplaceAuthored ? 1 : 0;
		static const char* const kAuthored[] = { "keep (respect normal alpha/gloss)", "replace (force rule roughness)" };
		if (ImGui::Combo("Authored Specular##mr_auth", &authoredIdx, kAuthored, IM_ARRAYSIZE(kAuthored))) {
			S.editRule.ReplaceAuthored = (authoredIdx == 1);
			changed = true;
		}

		static const char* const kSss[] = { "none", "leaf", "cloth", "wax", "marble", "snow", "flesh", "plastic" };
		int sssIdx = std::clamp(S.editRule.Sss, 0, 7);
		if (ImGui::Combo("Subsurface (SSS)##mr_sss", &sssIdx, kSss, IM_ARRAYSIZE(kSss))) {
			S.editRule.Sss = sssIdx;
			changed = true;
		}

		changed |= ImGui::ColorEdit3("Debug View Tint##mr_tint", S.editRule.Tint, ImGuiColorEditFlags_NoInputs);

		if (changed) {
			S.ruleDirty = true;
			if (S.editRule.Name == "default") S.editRule.Name = "custom";
			ApplyRuleToTargets(S.editRule);
		}

		ImGui::Spacing();
		if (ImGui::Button("Save Custom Class & Assign##mr_save_custom")) {
			std::string clsName = SanitizeClassName(S.customClassName);
			if (clsName.empty()) {
				char clsBuf[32];
				snprintf(clsBuf, sizeof(clsBuf), "ed_%08x", Fnv1a32(part.normDiffuse));
				clsName = clsBuf;
			}
			std::vector<PendingRuleWrite> batch;
			PendingRuleWrite cw;
			cw.kind = PendingRuleWrite::Kind::CustomClass;
			cw.className = clsName;
			cw.customRule = S.editRule;
			cw.customRule.Name = clsName;
			batch.push_back(std::move(cw));

			if (S.assignScope == AssignScope::MeshTexture && part.hasRealMeshName) {
				batch.push_back({ PendingRuleWrite::Kind::MeshRule, part.meshName, part.normDiffuse, clsName, {} });
			} else if (S.assignScope == AssignScope::AllObjectParts) {
				std::unordered_set<std::string> uniq;
				for (const TargetPart& tp : S.parts) {
					if (uniq.insert(tp.normDiffuse).second)
						batch.push_back({ PendingRuleWrite::Kind::FileRule, {}, tp.normDiffuse, clsName, {} });
				}
			} else if (S.assignScope == AssignScope::FolderFinal && !folderPrefix.empty()) {
				batch.push_back({ PendingRuleWrite::Kind::FolderRule, {}, folderPrefix, clsName, {} });
			} else {
				batch.push_back({ PendingRuleWrite::Kind::FileRule, {}, part.normDiffuse, clsName, {} });
			}

			if (UpsertUserRulesBatch(batch, true)) {
				S.brushClassName = clsName;
				SetStatus("Saved custom class '" + clsName + "' to VegasShaders.materials.user.txt");
			}
		}
	}

	// 4. Managed User Overrides List
	ImGui::Spacing();
	DrawManagedUserRulesSection();
	DrawLoadedOverridesSection();
}

void DrawEditorBody(bool insideFloating) {
	if (S.useEquippedWeapon && !S.modal.openRequested && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId))
		RefreshEquippedWeapon(false);

	// 1. Target Selection & Mode Row
	if (ImGui::Checkbox("Equipped Weapon##mated_eq", &S.useEquippedWeapon)) {
		if (S.useEquippedWeapon) {
			S.picking = false;
			if (S.paintMode) ExitPaintMode();
			RefreshEquippedWeapon(true);
		}
	}
	ImGuiManager::StudioRecordWidget("Equipped Weapon", "checkbox");
	ImGui::SameLine();
	if (ImGui::Button("Pick Object##mated_pick")) {
		S.useEquippedWeapon = false;
		if (S.paintMode) ExitPaintMode();
		S.picking = true;
		S.pickSkipFrames = 2;
		S.menuHiddenForPick = true;
	}
	ImGuiManager::StudioRecordWidget("Pick Object", "button");
	ImGui::SameLine();
	if (ImGui::Button("Paint Mode##mated_paint")) {
		EnterPaintMode();
	}
	ImGuiManager::StudioRecordWidget("Paint Mode", "button");
	if (ImGui::IsItemHovered()) {
		ImGui::SetTooltip("Enter interactive viewport brush mode: click meshes to assign material classes live,\nMiddle-click / Alt+Click for Eyedropper, Right-click / Ctrl+Z to Undo, V to toggle Material View.");
	}
	// Row 2: View / Window / Full Dialog Reset (kept on its own row so nothing clips in the docked PBR pane)
	const bool dbgOn = IsMaterialDebugViewOn();
	if (dbgOn) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.52f, 0.34f, 1.0f));
	if (ImGui::SmallButton(dbgOn ? "Material View: ON##mated_dbg" : "Material View: OFF##mated_dbg")) {
		SetMaterialDebugView(!dbgOn);
	}
	ImGuiManager::StudioRecordWidget(dbgOn ? "Material View: ON" : "Material View: OFF", "button");
	if (dbgOn) ImGui::PopStyleColor();
	ImGui::SameLine();
	if (ImGui::SmallButton(insideFloating ? "Dock##mated_dock" : "Pop Out##mated_pop")) {
		S.detachedWindow = !insideFloating;
	}
	ImGuiManager::StudioRecordWidget(insideFloating ? "Dock" : "Pop Out", "button");
	ImGui::SameLine();
	ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.55f, 0.18f, 0.18f, 1.0f));
	ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.70f, 0.22f, 0.22f, 1.0f));
	ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.45f, 0.14f, 0.14f, 1.0f));
	if (ImGui::SmallButton("Cancel & Reset##mated_reset_all")) {
		ResetEntireDialog();
	}
	ImGui::PopStyleColor(3);
	ImGuiManager::StudioRecordWidget("Cancel & Reset", "button");
	if (ImGui::IsItemHovered()) {
		ImGui::SetTooltip("Cancel everything you just did: discard all unsaved material rules & _rmaos previews,\nturn off Material View, clear the picked object, and reset the entire dialog.");
	}

	if (S.parts.empty()) {
		ImGui::Spacing();
		ImGui::PushTextWrapPos(0.0f);
		ImGui::TextDisabled("%s", S.useEquippedWeapon
			? "No equipped first-person weapon geometry found. Draw a weapon, click 'Pick Object', or open 'Paint Mode'."
			: "Check 'Equipped Weapon', click 'Pick Object', or use 'Paint Mode' to assign & edit PBR materials.");
		ImGui::PopTextWrapPos();
		if (!S.stagedWrites.empty()) {
			ImGui::Spacing();
			ImGui::TextColored(ImVec4(0.45f, 0.88f, 1.0f, 1.0f), "%zu staged paint assignment%s live:", S.stagedWrites.size(), S.stagedWrites.size() == 1 ? "" : "s");
			ImGui::SameLine();
			if (ImGui::SmallButton("Save All##mated_empty_save")) SaveAllStagedWrites();
			ImGui::SameLine();
			if (ImGui::SmallButton("Discard##mated_empty_disc")) ClearAllTrackedLiveRules();
		}
		ImGui::Spacing();
		DrawManagedUserRulesSection();
		DrawLoadedOverridesSection();
		if (!S.statusMsg.empty() && NowMs() < S.statusUntilMs) {
			ImGui::Spacing();
			ImGui::TextColored(S.statusIsError ? ImVec4(1.0f, 0.4f, 0.35f, 1.0f) : ImVec4(0.45f, 0.92f, 0.55f, 1.0f),
				"%s", S.statusMsg.c_str());
		}
		return;
	}

	ImGui::Text("Target: %s (%d part%s)", S.objectLabel.c_str(), (int)S.parts.size(), S.parts.size() == 1 ? "" : "s");

	// Part / texture dropdown
	if (S.selectedPartIdx >= (int)S.parts.size()) S.selectedPartIdx = 0;
	// UNOFFICIAL 2026-12-08: mesh names go through PartLabel: ImGui stops drawing a label at "##" and a line break pushes it out of
	// the box (owner: the drop-down stayed blank for the equipped weapon while the Diffuse line below showed its texture).
	auto PartLabel = [](const TargetPart& part, bool fullPath) {
		std::string name = part.meshName;
		for (char& c : name) if ((unsigned char)c < 32) c = ' ';
		for (size_t at = name.find("##"); at != std::string::npos; at = name.find("##", at)) name.replace(at, 2, "# ");
		const size_t first = name.find_first_not_of(' ');
		name = first == std::string::npos ? std::string() : name.substr(first);
		if (name.empty()) name = "(unnamed)";
		std::string path = fullPath ? part.normDiffuse : FileNameOf(part.normDiffuse);
		for (size_t at = path.find("##"); at != std::string::npos; at = path.find("##", at)) path.replace(at, 2, "# ");
		return name + "  [" + path + "]";
	};
	std::string previewLabel = PartLabel(S.parts[S.selectedPartIdx], false);
	ImGui::SetNextItemWidth(-1.0f);
	if (ImGui::BeginCombo("##mated_part", previewLabel.c_str())) {
		for (int i = 0; i < (int)S.parts.size(); ++i) {
			const bool isSel = (i == S.selectedPartIdx);
			std::string item = PartLabel(S.parts[i], true);
			ImGui::PushID(i);
			const bool picked = ImGui::Selectable(item.c_str(), isSel);
			ImGui::PopID();
			if (picked) {
				S.selectedPartIdx = i;
				S.loadedRmaosPath.clear();
				S.loadedPartKey.clear();
				SyncStateForSelectedPart();
			}
			if (isSel) ImGui::SetItemDefaultFocus();
		}
		ImGui::EndCombo();
	}
	SyncStateForSelectedPart();
	const TargetPart& curPart = S.parts[S.selectedPartIdx];
	ImGui::TextDisabled("Mesh: %s  |  Diffuse: %s", curPart.hasRealMeshName ? curPart.meshName.c_str() : "(unnamed)", curPart.normDiffuse.c_str());

	ImGui::Spacing();
	if (ImGui::BeginTabBar("##mated_tabs")) {
		const ImGuiTabItemFlags rmaosFlags = S.requestSelectRmaosTab ? ImGuiTabItemFlags_SetSelected : 0;
		if (S.requestSelectRmaosTab) S.requestSelectRmaosTab = false;
		if (ImGui::BeginTabItem("Material Rules (Assign & Edit)")) {
			S.editorTab = 1;
			DrawMaterialRulesTab(curPart);
			ImGui::EndTabItem();
		}
		if (ImGui::BeginTabItem("_rmaos.dds Map Tuner & Saver", nullptr, rmaosFlags)) {
			S.editorTab = 0;
			DrawRmaosTunerTab(curPart);
			ImGui::EndTabItem();
		}
		ImGui::EndTabBar();
	}

	if (!S.statusMsg.empty() && NowMs() < S.statusUntilMs) {
		ImGui::Spacing();
		ImGui::TextColored(S.statusIsError ? ImVec4(1.0f, 0.4f, 0.35f, 1.0f) : ImVec4(0.45f, 0.92f, 0.55f, 1.0f),
			"%s", S.statusMsg.c_str());
	}
}

void DrawHoverInspectorCard(ImDrawList* dl, const ImGuiIO& io) {
	if (!dl || !S.hover.valid || io.WantCaptureMouse) return;

	const std::string cls = S.hover.matchInfo.rule.Name.empty() ? "default" : S.hover.matchInfo.rule.Name;
	char line1[256], line2[256], line3[320], line4[320];
	snprintf(line1, sizeof(line1), "Class: %s   (%.0f u)", cls.c_str(), S.hover.hitDist);
	snprintf(line2, sizeof(line2), "Mesh:  %s", S.hover.hasRealMeshName ? S.hover.meshName.c_str() : "(unnamed)");
	snprintf(line3, sizeof(line3), "Tex:   %s", S.hover.normDiffuse.c_str());
	snprintf(line4, sizeof(line4), "Why:   %s", S.hover.matchInfo.matchDesc.c_str());
	const char* line5 = S.hover.hasRmaos ? "Note:  _rmaos.dds active (overrides rule rough/metal)" : nullptr;

	const float padX = 10.0f, padY = 7.0f, rowH = 16.0f;
	float maxW = ImGui::CalcTextSize(line1).x + 18.0f;
	maxW = (std::max)(maxW, ImGui::CalcTextSize(line2).x);
	maxW = (std::max)(maxW, ImGui::CalcTextSize(line3).x);
	maxW = (std::max)(maxW, ImGui::CalcTextSize(line4).x);
	if (line5) maxW = (std::max)(maxW, ImGui::CalcTextSize(line5).x);
	const float boxW = (std::min)(maxW + padX * 2.0f, io.DisplaySize.x - 24.0f);
	const float boxH = padY * 2.0f + rowH * (line5 ? 5.0f : 4.0f);

	float x = io.MousePos.x + 18.0f;
	float y = io.MousePos.y + 18.0f;
	if (x + boxW > io.DisplaySize.x - 10.0f) x = io.MousePos.x - boxW - 18.0f;
	if (y + boxH > io.DisplaySize.y - 10.0f) y = io.MousePos.y - boxH - 18.0f;
	x = std::clamp(x, 10.0f, (std::max)(10.0f, io.DisplaySize.x - boxW - 10.0f));
	y = std::clamp(y, 10.0f, (std::max)(10.0f, io.DisplaySize.y - boxH - 10.0f));

	dl->AddRectFilled(ImVec2(x, y), ImVec2(x + boxW, y + boxH), IM_COL32(12, 16, 22, 225), 5.0f);
	dl->AddRect(ImVec2(x, y), ImVec2(x + boxW, y + boxH), IM_COL32(150, 185, 225, 200), 5.0f);

	const ImU32 swCol = RuleSwatchU32(S.hover.matchInfo.rule);
	dl->AddRectFilled(ImVec2(x + padX, y + padY + 2.0f), ImVec2(x + padX + 11.0f, y + padY + 13.0f), swCol, 2.0f);
	dl->AddRect(ImVec2(x + padX, y + padY + 2.0f), ImVec2(x + padX + 11.0f, y + padY + 13.0f), IM_COL32(20, 20, 20, 220), 2.0f);
	dl->AddText(ImVec2(x + padX + 16.0f, y + padY), IM_COL32(245, 248, 255, 255), line1);
	dl->AddText(ImVec2(x + padX, y + padY + rowH * 1.0f), IM_COL32(215, 225, 238, 255), line2);
	dl->AddText(ImVec2(x + padX, y + padY + rowH * 2.0f), IM_COL32(190, 205, 222, 255), line3);
	dl->AddText(ImVec2(x + padX, y + padY + rowH * 3.0f), IM_COL32(175, 220, 185, 255), line4);
	if (line5) {
		dl->AddText(ImVec2(x + padX, y + padY + rowH * 4.0f), IM_COL32(255, 205, 80, 255), line5);
	}
}

void DrawPaintModeOverlay() {
	const ImGuiIO& io = ImGui::GetIO();
	ImDrawList* dl = ImGui::GetForegroundDrawList();

	// Floating bottom-center Paint Mode toolbar (never overlaps top-left Debug Key; real ImGui window so io.WantCaptureMouse blocks painting behind it)
	const float barW = 880.0f;
	ImGui::SetNextWindowPos(ImVec2((std::max)(14.0f, (io.DisplaySize.x - barW) * 0.5f), (std::max)(14.0f, io.DisplaySize.y - 122.0f)), ImGuiCond_FirstUseEver);
	ImGui::SetNextWindowBgAlpha(0.90f);
	const ImGuiWindowFlags flags = ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings;
	bool keepOpen = true;
	bool cancelAllRequested = false;
	if (ImGui::Begin("Material Paint & Inspect Mode###NVR_MatPaintBar", &keepOpen, flags)) {
		ImGui::TextUnformatted("Brush:");
		ImGui::SameLine();
		DrawClassCombo("##paint_cls", S.brushClassName, 155.0f);

		ImGui::SameLine();
		ImGui::TextUnformatted("Scope:");
		ImGui::SameLine();
		static const char* const kPaintScopes[] = { "Texture (file)", "All Parts (files)", "Folder (final)", "Mesh + Tex (mesh)" };
		int pScope = (int)S.paintScope;
		ImGui::SetNextItemWidth(155.0f);
		if (ImGui::Combo("##paint_scope", &pScope, kPaintScopes, IM_ARRAYSIZE(kPaintScopes))) {
			S.paintScope = (AssignScope)pScope;
		}

		ImGui::SameLine();
		const bool dbgOn = IsMaterialDebugViewOn();
		if (dbgOn) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.52f, 0.34f, 1.0f));
		if (ImGui::Button(dbgOn ? "Material View: ON (V)##p_dbg" : "Material View: OFF (V)##p_dbg")) {
			SetMaterialDebugView(!dbgOn);
			S.paintRestoresDebugView = false; // user explicitly chose state
		}
		if (dbgOn) ImGui::PopStyleColor();

		// Row 2: Undo / Save / Discard / Auto View / Done / Cancel & Reset
		char undoBtn[48], saveBtn[64];
		snprintf(undoBtn, sizeof(undoBtn), "Undo (%zu)##p_undo", S.paintUndo.size());
		snprintf(saveBtn, sizeof(saveBtn), "Save All (%zu)##p_save", S.stagedWrites.size());
		if (ImGui::Button(undoBtn)) UndoLastPaintStroke();
		ImGuiManager::StudioRecordWidget("Undo", "button");
		ImGui::SameLine();
		if (ImGui::Button(saveBtn)) SaveAllStagedWrites();
		ImGuiManager::StudioRecordWidget("Save All", "button");
		ImGui::SameLine();
		if (ImGui::Button("Discard All##p_disc")) {
			ClearAllTrackedLiveRules();
			SetStatus("Discarded all staged paint changes.");
		}
		ImGuiManager::StudioRecordWidget("Discard All", "button");
		ImGui::SameLine();
		ImGui::Checkbox("Auto Material View##p_autodbg", &S.autoDebugViewOnPaint);
		ImGuiManager::StudioRecordWidget("Auto Material View", "checkbox");
		ImGui::SameLine();
		if (ImGui::Button("Done (ESC)##p_done")) keepOpen = false;
		ImGuiManager::StudioRecordWidget("Done (ESC)", "button");
		ImGui::SameLine();
		ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.55f, 0.18f, 0.18f, 1.0f));
		ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.70f, 0.22f, 0.22f, 1.0f));
		ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.45f, 0.14f, 0.14f, 1.0f));
		if (ImGui::Button("Cancel & Reset##p_cancel_all")) cancelAllRequested = true;
		ImGui::PopStyleColor(3);
		ImGuiManager::StudioRecordWidget("Cancel & Reset", "button");
		if (ImGui::IsItemHovered()) {
			ImGui::SetTooltip("Cancel everything you just did: discard all unsaved paint & preview changes,\nturn off Material View, exit Paint Mode, and reset the entire Material Editor dialog.");
		}

		ImGui::TextDisabled("LMB: Paint  |  MMB or Alt+LMB: Eyedropper  |  RMB or Ctrl+Z: Undo  |  V: Material View  |  ESC: Done");
		if (!S.statusMsg.empty() && NowMs() < S.statusUntilMs) {
			ImGui::TextColored(S.statusIsError ? ImVec4(1.0f, 0.4f, 0.35f, 1.0f) : ImVec4(0.45f, 0.92f, 0.55f, 1.0f),
				"%s", S.statusMsg.c_str());
		}
	}
	ImGui::End();

	if (cancelAllRequested) {
		ResetEntireDialog();
		return;
	}

	DWORD fgPid = 0;
	if (HWND fg = GetForegroundWindow()) GetWindowThreadProcessId(fg, &fgPid);
	const bool appFocused = (fgPid == GetCurrentProcessId());
	const bool keyV = appFocused && ((GetAsyncKeyState('V') & 0x8000) != 0);
	const bool keyZ = appFocused && ((GetAsyncKeyState('Z') & 0x8000) != 0);
	const bool keyEsc = appFocused && ((GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0);
	const bool ctrlHeld = appFocused && ((GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0);
	const bool altHeld = appFocused && ((GetAsyncKeyState(VK_MENU) & 0x8000) != 0);
	const bool popupOpen = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);

	if (!keepOpen || (keyEsc && !S.prevKeyEsc && !io.WantTextInput && !popupOpen)) {
		S.prevKeyEsc = keyEsc;
		ExitPaintMode();
		return;
	}
	if (!io.WantTextInput && !popupOpen) {
		if (keyV && !S.prevKeyV) {
			SetMaterialDebugView(!IsMaterialDebugViewOn());
			S.paintRestoresDebugView = false;
		}
		if (ctrlHeld && keyZ && !S.prevKeyZ) {
			UndoLastPaintStroke();
		}
	}
	S.prevKeyV = keyV;
	S.prevKeyZ = keyZ;
	S.prevKeyEsc = keyEsc;

	// Crosshair ring tinted with the active brush class color
	if (dl && !io.WantCaptureMouse) {
		const MaterialRules::Rule* brushPtr = FindCachedClassRule(S.brushClassName);
		const ImU32 ringCol = brushPtr ? RuleSwatchU32(*brushPtr) : IM_COL32(80, 80, 86, 255);
		dl->AddCircle(io.MousePos, 10.0f, IM_COL32(12, 14, 18, 230), 24, 3.0f);
		dl->AddCircle(io.MousePos, 10.0f, ringCol, 24, 1.8f);
	}

	UpdateHoverInspector(false);
	DrawHoverInspectorCard(dl, io);

	if (S.pickSkipFrames > 0) {
		S.pickSkipFrames--;
		return;
	}
	if (!io.WantCaptureMouse) {
		if (ImGui::IsMouseClicked(ImGuiMouseButton_Middle) || (altHeld && ImGui::IsMouseClicked(ImGuiMouseButton_Left))) {
			if (!EyedropperUnderCursor()) S.pickFailMsgUntilMs = NowMs() + 1500.0;
		} else if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
			if (!PaintObjectUnderCursor()) S.pickFailMsgUntilMs = NowMs() + 1500.0;
		} else if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
			if (!UndoLastPaintStroke()) SetStatus("Nothing to undo (press ESC to exit Paint Mode).");
		}
	}
}

} // namespace

// ---- Public Interface --------------------------------------------------------------------------------------------------------

void DrawPanel() {
	ImGui::PushID("MaterialEditorPanel");
	if (S.detachedWindow) {
		ImGui::TextDisabled("Material & Map Editor is popped out into a floating window.");
		ImGui::SameLine();
		if (ImGui::SmallButton("Dock Back Here")) S.detachedWindow = false;
	} else {
		DrawEditorBody(false);
	}
	ImGui::PopID();
}

void DrawDebugLegend() {
	if (!TheShaderManager || !TheShaderManager->Shaders.PBR) return;
	const auto& mr = TheShaderManager->Shaders.PBR->MaterialRulesSettings;
	if (!mr.Enabled || !mr.DebugView) return;
	ImDrawList* dl = ImGui::GetForegroundDrawList();
	if (!dl) return;

	const uint32_t rev = MaterialRules::MaterialRevision();
	if (S.legendRevision != rev) {
		S.legendRevision = rev;
		S.legendItems.clear();
		const std::vector<MaterialRules::Rule> all = MaterialEditorBridge::ListMaterialClasses();
		S.legendItems.reserve(all.size());
		for (const MaterialRules::Rule& r : all) {
			if (r.Name.empty() || r.Name == "default") continue;
			if (r.Name.compare(0, 3, "ed_") == 0) continue;
			S.legendItems.push_back({ r.Name, RuleSwatchU32(r) });
		}
	}
	if (S.legendItems.empty()) return;

	const int cols = (S.legendItems.size() > 24) ? 4 : 3;
	const int rows = ((int)S.legendItems.size() + cols - 1) / cols;
	constexpr float kPadX = 10.0f, kPadY = 8.0f, kHeaderH = 20.0f;
	constexpr float kColW = 116.0f, kRowH = 16.0f;
	const float x0 = 14.0f, y0 = 14.0f;
	const float w = kPadX * 2.0f + kColW * (float)cols;
	const float h = kPadY * 2.0f + kHeaderH + kRowH * (float)rows;
	dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + w, y0 + h), IM_COL32(12, 16, 22, 205), 5.0f);
	dl->AddRect(ImVec2(x0, y0), ImVec2(x0 + w, y0 + h), IM_COL32(130, 165, 210, 180), 5.0f);
	dl->AddText(ImVec2(x0 + kPadX, y0 + kPadY), IM_COL32(235, 240, 248, 255), "MaterialRules Debug Key");
	for (int i = 0; i < (int)S.legendItems.size(); ++i) {
		const int col = i / rows;
		const int row = i % rows;
		const float ix = x0 + kPadX + (float)col * kColW;
		const float iy = y0 + kPadY + kHeaderH + (float)row * kRowH;
		dl->AddRectFilled(ImVec2(ix, iy + 2.0f), ImVec2(ix + 10.0f, iy + 12.0f), S.legendItems[i].color, 2.0f);
		dl->AddRect(ImVec2(ix, iy + 2.0f), ImVec2(ix + 10.0f, iy + 12.0f), IM_COL32(20, 20, 20, 200), 2.0f);
		dl->PushClipRect(ImVec2(ix + 14.0f, iy), ImVec2(ix + kColW - 4.0f, iy + kRowH), true);
		dl->AddText(ImVec2(ix + 15.0f, iy), IM_COL32(230, 234, 240, 255), S.legendItems[i].label.c_str());
		dl->PopClipRect();
	}
}

void DrawOverlayAndFloating() {
	if (S.paintMode) {
		DrawPaintModeOverlay();
		return;
	}

	if (S.picking) {
		ImDrawList* dl = ImGui::GetForegroundDrawList();
		const ImGuiIO& io = ImGui::GetIO();
		const char* banner = (NowMs() < S.pickFailMsgUntilMs)
			? "No editable object under cursor - Left-click an object  |  Right-click / ESC to cancel"
			: "PBR Scene Pick Mode - Left-click any object in the world  |  Right-click / ESC to cancel";
		const ImVec2 sz = ImGui::CalcTextSize(banner);
		const float cx = io.DisplaySize.x * 0.5f;
		dl->AddRectFilled(ImVec2(cx - sz.x * 0.5f - 16.0f, 18.0f), ImVec2(cx + sz.x * 0.5f + 16.0f, 44.0f),
			IM_COL32(14, 18, 24, 225), 6.0f);
		dl->AddRect(ImVec2(cx - sz.x * 0.5f - 16.0f, 18.0f), ImVec2(cx + sz.x * 0.5f + 16.0f, 44.0f),
			IM_COL32(235, 195, 95, 220), 6.0f);
		dl->AddText(ImVec2(cx - sz.x * 0.5f, 24.0f), IM_COL32(245, 232, 185, 255), banner);

		// Crosshair highlight + live hover inspector at cursor
		dl->AddCircle(io.MousePos, 9.0f, IM_COL32(245, 210, 100, 230), 20, 1.5f);
		UpdateHoverInspector(false);
		DrawHoverInspectorCard(dl, io);

		if ((GetAsyncKeyState(VK_ESCAPE) & 0x8000) || ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
			S.picking = false;
			S.menuHiddenForPick = false;
			S.hover.valid = false;
			return;
		}
		if (S.pickSkipFrames > 0) {
			S.pickSkipFrames--;
			return;
		}
		if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !io.WantCaptureMouse) {
			if (TryPickSceneObjectUnderCursor()) {
				S.picking = false;
				S.menuHiddenForPick = false;
				S.hover.valid = false;
				SyncStateForSelectedPart();
				SetStatus("Picked object: " + S.objectLabel);
			} else {
				S.pickFailMsgUntilMs = NowMs() + 2000.0;
			}
		}
		return;
	}

	if (S.detachedWindow) {
		ImGui::SetNextWindowSize(ImVec2(520.0f, 560.0f), ImGuiCond_FirstUseEver);
		bool open = true;
		if (ImGui::Begin("PBR Material & Map Editor###NVR_MaterialEditor", &open)) {
			DrawEditorBody(true);
		}
		ImGui::End();
		if (!open) S.detachedWindow = false;
	}

	DrawOverwriteConfirmationModal();
}

bool RaycastScreen(float screenX, float screenY, RaycastHit& out) {
	out = RaycastHit();
	NiGeometry* hitGeo = nullptr;
	NiNode* root = nullptr;
	float hitDist = 0.0f;
	NiPoint3 hitPos = {};
	if (!RaycastAtScreenPos(screenX, screenY, hitGeo, root, hitDist, &hitPos, false) || !hitGeo)
		return false;
	TargetPart part;
	if (!ExtractPartFromGeometry(hitGeo, part)) return false;

	out.hit = true;
	out.meshName = part.meshName;
	out.hasRealMeshName = part.hasRealMeshName;
	out.normDiffuse = part.normDiffuse;
	out.dist = hitDist;
	out.hitPos[0] = hitPos.x; out.hitPos[1] = hitPos.y; out.hitPos[2] = hitPos.z;
	if (hitGeo->m_kWorldBound) {
		out.boundCenter[0] = hitGeo->m_kWorldBound->Center.x;
		out.boundCenter[1] = hitGeo->m_kWorldBound->Center.y;
		out.boundCenter[2] = hitGeo->m_kWorldBound->Center.z;
		out.boundRadius = hitGeo->m_kWorldBound->Radius;
	}
	out.refFormId = GpuDrivenWorld::ResolveGeometryRefFid(hitGeo);
	const MaterialRules::MeshSignals sig = BuildSignalsForPart(part);
	MaterialEditorBridge::QueryRuleDetailed(part.normDiffuse, part.hasRealMeshName ? part.meshName.c_str() : nullptr, out.ruleInfo, &sig);
	const MaterialEditorBridge::RmaosStatus rm = MaterialEditorBridge::QueryRmaos(part.normDiffuse);
	out.hasRmaos = rm.hasLoose || rm.hasBsa;
	out.hasSpecular = part.hasSpecular;
	out.hasEnvMap = part.hasEnvMap;
	out.envMapScale = part.envMapScale;
	out.glossiness = part.glossiness;
	return true;
}

static bool ProjectWorldBound(const NiCamera* cam, const NiPoint3& center, float radius, float dispW, float dispH, float outRect[4]) {
	const NiMatrix33& axes = cam->m_worldTransform.rot;
	const NiPoint3 fwd  = { axes.data[0][0], axes.data[1][0], axes.data[2][0] };
	const NiPoint3 up   = { axes.data[0][1], axes.data[1][1], axes.data[2][1] };
	const NiPoint3 side = { axes.data[0][2], axes.data[1][2], axes.data[2][2] };
	const NiPoint3 d = {
		center.x - cam->m_worldTransform.pos.x,
		center.y - cam->m_worldTransform.pos.y,
		center.z - cam->m_worldTransform.pos.z
	};
	const float z = d.x * fwd.x + d.y * fwd.y + d.z * fwd.z;
	if (z <= 1.0f) return false;
	const float x = d.x * side.x + d.y * side.y + d.z * side.z;
	const float y = d.x * up.x + d.y * up.y + d.z * up.z;
	const float w = cam->Frustum.Right - cam->Frustum.Left;
	const float h = cam->Frustum.Top - cam->Frustum.Bottom;
	if (fabsf(w) < 1e-5f || fabsf(h) < 1e-5f) return false;
	const float sumX = cam->Frustum.Right + cam->Frustum.Left;
	const float sumY = cam->Frustum.Top + cam->Frustum.Bottom;
	const float ndcX = (2.0f * (x / z) - sumX) / w;
	const float ndcY = (2.0f * (y / z) - sumY) / h;
	const float sx = (ndcX * 0.5f + 0.5f) * dispW;
	const float sy = (0.5f - ndcY * 0.5f) * dispH;
	const float rx = (radius / z) / w * dispW;
	const float ry = (radius / z) / h * dispH;
	outRect[0] = sx - rx;
	outRect[1] = sy - ry;
	outRect[2] = rx * 2.0f;
	outRect[3] = ry * 2.0f;
	return (sx + rx >= 0.0f && sx - rx <= dispW && sy + ry >= 0.0f && sy - ry <= dispH);
}

std::vector<SceneObjectInfo> QuerySceneObjects(float maxRadius, const char* filter, bool onscreenOnly, int maxResults) {
	std::vector<SceneObjectInfo> results;
	NiCamera* cam = WorldSceneGraph ? WorldSceneGraph->camera : nullptr;
	if (!cam || !WorldSceneGraph) return results;
	if (maxRadius <= 0.0f) maxRadius = 2500.0f;
	if (maxResults <= 0) maxResults = 60;
	if (maxResults > 256) maxResults = 256;

	float dispW = ImGui::GetIO().DisplaySize.x, dispH = ImGui::GetIO().DisplaySize.y;
	if ((dispW <= 1.0f || dispH <= 1.0f) && TheRenderManager && TheRenderManager->device) {
		D3DVIEWPORT9 vp = {};
		if (SUCCEEDED(TheRenderManager->device->GetViewport(&vp)) && vp.Width > 1 && vp.Height > 1) {
			dispW = (float)vp.Width; dispH = (float)vp.Height;
		}
	}
	const NiPoint3 camPos = cam->m_worldTransform.pos;
	const NiAVObject* fpRoot = Player ? Player->firstPersonNiNode : nullptr;
	std::unordered_set<const void*> visited;

	struct WalkCtx {
		const NiCamera* cam;
		const NiAVObject* fpRoot;
		NiPoint3 camPos;
		float maxRadius;
		float dispW, dispH;
		const char* filter;
		bool onscreenOnly;
		std::unordered_set<const void*>& visited;
		std::vector<SceneObjectInfo>& out;
	} ctx = { cam, fpRoot, camPos, maxRadius, dispW, dispH, filter, onscreenOnly, visited, results };

	auto walk = [&](auto&& self, NiAVObject* obj, int depth) -> void {
		if (!obj || depth > 48 || !ctx.visited.insert(obj).second) return;
		if (obj == ctx.fpRoot || (obj->m_flags & NiAVObject::NiFlags::APP_CULLED)) return;
		if (obj->IsGeometry()) {
			NiGeometry* g = (NiGeometry*)obj;
			if (!g->m_kWorldBound || g->m_kWorldBound->Radius <= 0.01f) return;
			const NiPoint3 c = g->m_kWorldBound->Center;
			const float dx = c.x - ctx.camPos.x, dy = c.y - ctx.camPos.y, dz = c.z - ctx.camPos.z;
			const float dist = sqrtf(dx * dx + dy * dy + dz * dz);
			if (dist > ctx.maxRadius) return;
			TargetPart part;
			if (!ExtractPartFromGeometry(g, part) || IsLodPart(part)) return;
			const uint32_t fid = GpuDrivenWorld::ResolveGeometryRefFid(g);
			if (ctx.filter && ctx.filter[0]) {
				char fidHex[16];
				snprintf(fidHex, sizeof(fidHex), "%08x", fid);
				if (!ContainsNoCase(part.meshName.c_str(), ctx.filter) &&
					!ContainsNoCase(part.normDiffuse.c_str(), ctx.filter) &&
					!ContainsNoCase(fidHex, ctx.filter)) {
					return;
				}
			}
			float srect[4] = {};
			const bool onScreen = ProjectWorldBound(ctx.cam, c, g->m_kWorldBound->Radius, ctx.dispW, ctx.dispH, srect);
			if (ctx.onscreenOnly && !onScreen) return;
			const MaterialRules::MeshSignals sig = BuildSignalsForPart(part);
			MaterialEditorBridge::RuleMatchInfo info;
			MaterialEditorBridge::QueryRuleDetailed(part.normDiffuse, part.hasRealMeshName ? part.meshName.c_str() : nullptr, info, &sig);
			const MaterialEditorBridge::RmaosStatus rm = MaterialEditorBridge::QueryRmaos(part.normDiffuse);
			SceneObjectInfo so;
			so.refFormId = fid;
			so.meshName = part.meshName;
			so.normDiffuse = part.normDiffuse;
			so.worldPos[0] = c.x; so.worldPos[1] = c.y; so.worldPos[2] = c.z;
			so.radius = g->m_kWorldBound->Radius;
			so.dist = dist;
			so.onscreen = onScreen;
			memcpy(so.screenRect, srect, sizeof(srect));
			so.matClass = info.rule.Name.empty() ? "default" : info.rule.Name;
			so.matWhy = info.matchDesc;
			so.hasRmaos = rm.hasLoose || rm.hasBsa;
			ctx.out.push_back(std::move(so));
			return;
		}
		if (NiNode* node = obj->IsNiNode()) {
			if (node->IsKindOf(NiSwitchNode::ms_RTTI)) {
				const NiSwitchNode* sw = (const NiSwitchNode*)node;
				if (sw->m_iIndex >= 0 && sw->m_iIndex < (SInt32)node->m_children.end && node->m_children.data)
					self(self, node->m_children.data[sw->m_iIndex], depth + 1);
				return;
			}
			if (node->m_children.data && node->m_children.end > 0) {
				for (UInt16 i = 0; i < node->m_children.end; ++i)
					self(self, node->m_children.data[i], depth + 1);
			}
		}
	};
	walk(walk, WorldSceneGraph, 0);

	std::sort(results.begin(), results.end(), [](const SceneObjectInfo& a, const SceneObjectInfo& b) {
		return a.dist < b.dist;
	});
	if ((int)results.size() > maxResults) results.resize((size_t)maxResults);
	return results;
}

bool ComputeFramePose(const char* target, float distOverride, float yawDeg, float pitchDeg, float outCamPos[3], float outCamRotDeg[2], std::string& outMatchedName) {
	if (!target || !target[0]) return false;
	float tx = 0.0f, ty = 0.0f, tz = 0.0f, rad = 40.0f;
	// Support literal "x,y,z" coordinate target
	if (sscanf(target, "%f,%f,%f", &tx, &ty, &tz) == 3) {
		outMatchedName = target;
	} else {
		const auto hits = QuerySceneObjects(12000.0f, target, false, 16);
		if (hits.empty()) return false;
		tx = hits[0].worldPos[0]; ty = hits[0].worldPos[1]; tz = hits[0].worldPos[2];
		rad = (std::max)(hits[0].radius, 16.0f);
		outMatchedName = hits[0].meshName;
	}
	const float dist = (distOverride > 1.0f) ? distOverride : std::clamp(rad * 2.4f, 90.0f, 900.0f);
	const float yawRad = yawDeg * 0.0174532925f;
	const float pitchRad = std::clamp(pitchDeg, -75.0f, 75.0f) * 0.0174532925f;
	// FNV yaw (Z angle, degrees): 0 = +Y (North), 90 = +X (East). Place camera at -dir from target.
	const float cosP = cosf(pitchRad);
	const float dirX = sinf(yawRad) * cosP;
	const float dirY = cosf(yawRad) * cosP;
	const float dirZ = -sinf(pitchRad);
	outCamPos[0] = tx - dirX * dist;
	outCamPos[1] = ty - dirY * dist;
	outCamPos[2] = tz - dirZ * dist;
	outCamRotDeg[0] = pitchDeg; // X angle (pitch, positive = look down in FNV)
	outCamRotDeg[1] = yawDeg;   // Z angle (yaw)
	return true;
}

bool IsPicking() {
	return S.picking || S.paintMode;
}

bool IsDetached() {
	return S.detachedWindow;
}

void OnOverlayClosed() {
	if (S.paintMode) {
		ExitPaintMode();
	}
	if (S.picking) {
		S.picking = false;
		S.menuHiddenForPick = false;
		S.hover.valid = false;
	}
}

void OnDeviceLost() {
	MaterialEditorBridge::ClearAllLiveRmaosPreviews();
	S.livePreviewPaths.clear();
	S.rmaosPreviewActive = false;
	for (TargetPart& tp : S.parts) tp.ReleaseTex();
	for (auto& kv : S.previewGpuByPath) {
		if (kv.second.tex) kv.second.tex->Release();
	}
	S.previewGpuByPath.clear();
	if (S.copyPs) { S.copyPs->Release(); S.copyPs = nullptr; }
	if (S.copyStateBlock) { S.copyStateBlock->Release(); S.copyStateBlock = nullptr; }
}

} // namespace MaterialEditor
