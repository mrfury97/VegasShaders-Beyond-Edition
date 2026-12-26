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
	bool        IsRmaosCompiled();
}

namespace MaterialEditor {
	void DrawPanel();
	void DrawOverlayAndFloating();
	void DrawDebugLegend();
	bool IsPicking();
	bool IsDetached();
	void OnOverlayClosed();
	void OnDeviceLost();
}
