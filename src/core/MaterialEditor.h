#pragma once

#include <d3d9.h>
#include <cstdint>
#include <string>
#include <vector>

#include "MaterialRules.h"

class NiSourceTexture;

// UNOFFICIAL: In-game PBR Material & _rmaos Map Editor bridge + ImGui UI (MaterialEditor.cpp / Render.cpp).
// Allows selecting the equipped weapon, click-picking, or brush-painting any object in the scene, then
// assigning named material classes or custom rules (saving to VegasShaders.materials.user.txt) or grading/saving _rmaos.dds maps.

namespace MaterialEditorBridge {
	struct RmaosStatus {
		bool               hasLoose = false;
		bool               hasBsa = false;
		std::string        activeFile;
		std::string        canonicalSaveFile;
		IDirect3DTexture9* liveTex = nullptr;
		bool               isAssetBankStub = false;
		uint32_t           assetWidth = 0;
		uint32_t           assetHeight = 0;
	};

	struct RuleMatchInfo {
		MaterialRules::Rule      rule;
		MaterialRules::MatchKind kind = MaterialRules::MatchKind::None;
		std::string              matchDesc;
		bool                     isFileRule = false;
		bool                     isMeshRule = false;
		bool                     hasLiveOverride = false;
	};

	struct LoadedOverrideFile {
		std::string label;
		std::string fullPath;
		int         ruleCount = 0;
		int         errorCount = 0;
	};

	bool        QueryRule(const std::string& normPath, const char* meshName, MaterialRules::Rule& outRule, bool& outIsFileRule, bool& outHasLiveOverride, const MaterialRules::MeshSignals* signals = nullptr);
	bool        QueryRuleDetailed(const std::string& normPath, const char* meshName, RuleMatchInfo& outInfo, const MaterialRules::MeshSignals* signals = nullptr);
	std::vector<MaterialRules::Rule> ListMaterialClasses();
	bool        FindClassRule(const std::string& className, MaterialRules::Rule& outRule);
	void        SetLiveRuleOverride(const std::string& normPath, const MaterialRules::Rule& rule);
	void        ClearLiveRuleOverride(const std::string& normPath);
	void        SetLiveMeshRuleOverride(const std::string& normMesh, const std::string& normPath, const MaterialRules::Rule& rule);
	void        ClearLiveMeshRuleOverride(const std::string& normMesh, const std::string& normPath);
	void        ClearAllLiveRuleOverrides();
	void        ReloadMaterialRulesFromDisk();

	RmaosStatus QueryRmaos(const std::string& normPath);
	bool        SetLiveRmaosPreview(const std::string& normPath, IDirect3DTexture9* previewTex);
	void        ClearLiveRmaosPreview(const std::string& normPath);
	void        ClearAllLiveRmaosPreviews();
	bool        CommitSavedRmaos(const std::string& normPath, const std::string& fullFilePath, const std::vector<char>& ddsBytes);

	std::string MaterialsFilePath();
	std::string UserMaterialsFilePath();
	std::string OverridesDirPath();
	std::vector<LoadedOverrideFile> ListLoadedOverrideFiles();
	bool        IsRmaosCompiled();
}

namespace MaterialEditor {
	void DrawPanel();
	void DrawOverlayAndFloating();
	void DrawDebugLegend();
	struct RaycastHit {
		bool        hit = false;
		std::string meshName;
		bool        hasRealMeshName = false;
		std::string normDiffuse;
		float       dist = 0.0f;
		float       hitPos[3] = {};
		float       boundCenter[3] = {};
		float       boundRadius = 0.0f;
		uint32_t    refFormId = 0u;
		MaterialEditorBridge::RuleMatchInfo ruleInfo;
		bool        hasRmaos = false;
		bool        hasSpecular = false;
		bool        hasEnvMap = false;
		float       envMapScale = 0.0f;
		float       glossiness = 0.0f;
	};

	struct SceneObjectInfo {
		uint32_t    refFormId = 0u;
		std::string meshName;
		std::string normDiffuse;
		float       worldPos[3] = {};
		float       radius = 0.0f;
		float       dist = 0.0f;
		bool        onscreen = false;
		float       screenRect[4] = {};
		std::string matClass;
		std::string matWhy;
		bool        hasRmaos = false;
	};

	bool RaycastScreen(float screenX, float screenY, RaycastHit& out);
	std::vector<SceneObjectInfo> QuerySceneObjects(float maxRadius, const char* filter, bool onscreenOnly, int maxResults);
	bool ComputeFramePose(const char* target, float distOverride, float yawDeg, float pitchDeg, float outCamPos[3], float outCamRotDeg[2], std::string& outMatchedName);

	bool IsPicking();
	bool IsDetached();
	void OnOverlayClosed();
	void OnDeviceLost();
}
