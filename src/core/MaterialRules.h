#pragma once

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// UNOFFICIAL material rules (docs/MATERIAL-RULES-PLAN.md): per-texture settings for the object shaders' PBR guess, picked
// from the diffuse texture's path by a small text table the user can edit (VegasShaders.materials.txt). Kept free
// of NVR's globals so the offline check (tests\material_rules.cpp) runs exactly this code over every texture in the game.
//
// Table lines (# starts a comment):
//   class   <name> metal=<off|guess|mask|full> strength=<0-1> rough=<min>-<max> reflections=<x> tint=<r>,<g>,<b> authored=<keep|replace>
//                                        authored (2026-11-05 VanillaBridge): keep (default) = where the game's own highlight data is
//                                        (normal map alpha + the mesh's glossiness) the highlight follows it and rough= only fills the
//                                        gap; replace = rough= decides as before
//   folder   <prefix> <class> [final|fallback] longest prefix wins; "final" decides before keywords, "fallback" yields to keywords, specific folders, pathwords, and live mesh signals
//   keyword  <word> <class> [not=<a>,<b>] the file name contains <word> and none of the not= words
//   pathword <word> <class> [not=<a>,<b>] a folder segment in the texture path contains <word> and none of the not= words
//   file     <path> <class>               one texture, before everything else (except mesh)
//   mesh     <meshName> <path|*> <class>  one mesh+texture pair (or wildcard * for any texture on that mesh), highest priority; quote names with spaces
//   strip    <prefix>                     a folder level to look through: "strip textures\nvdlc01" makes
//                                         textures\nvdlc01\clutter\x.dds match as textures\clutter\x.dds
// Order: mesh, file, final folder, keyword, folder, pathword, fallback folder, else no rule (today's look). The class "default" is no rule too.
namespace MaterialRules {

	inline std::atomic<uint32_t> gMaterialRevision{ 1u };
	inline std::atomic<bool>     gDebugViewActive{ false };
	inline uint32_t MaterialRevision() { return gMaterialRevision.load(std::memory_order_relaxed); }
	inline void BumpMaterialRevision() { gMaterialRevision.fetch_add(1u, std::memory_order_relaxed); }

	enum Metal { MetalGuess = 0, MetalMask = 1, MetalFull = 2, MetalOff = 3 };
	enum SssProfile {
		SssNone = 0, SssLeaf = 1, SssCloth = 2, SssWax = 3,
		SssMarble = 4, SssSnow = 5, SssFlesh = 6, SssPlastic = 7
	};

	enum class MatchKind : int {
		MeshExact = 0, // mesh <meshName> <path|*> <class>
		Exact = 1,     // file <path>
		Final = 2,     // folder <prefix> <class> final
		Keyword = 3,   // keyword <word> <class>
		Folder = 4,    // folder <prefix> <class>
		PathWord = 5,  // pathword <word> <class> (matches directory segments before last '\')
		Fallback = 6,  // folder <prefix> <class> fallback (broad top-level bucket)
		None = 7       // default (rule 0)
	};

	struct MatchResult {
		int Rule = 0;
		MatchKind Kind = MatchKind::None;
		bool IsBroad() const { return Kind == MatchKind::Fallback || Kind == MatchKind::None; }
	};

	struct MeshSignals {
		const char* MeshName = nullptr;
		bool IsFaceGen = false;
		bool IsHair = false;
		bool IsEyeEnv = false;
		bool IsWindowEnv = false;
		bool IsRefraction = false;
		bool IsDecal = false;
		bool IsSkinned = false;
		bool HasEnvMap = false;
		bool HasEnvMask = false;
		float EnvMapScale = 0.0f;
		bool HasSpecular = true;
		bool HasMaterial = false;
		float Glossiness = 0.0f;
		float SpecularLuma = 0.0f;
		bool IsEmissive = false;
	};

	inline int SssModelId(int sss) {
		switch (sss) {
			case SssLeaf:    return 5;
			case SssCloth:   return 3;
			case SssWax:
			case SssPlastic: return 11;
			case SssMarble:  return 12;
			case SssSnow:    return 13;
			case SssFlesh:   return 14;
			default:         return 0;
		}
	}

	inline int InferSssFromClass(const std::string& name) {
		if (name.find("plant") != std::string::npos || name.find("leaf") != std::string::npos || name.find("foliage") != std::string::npos) return SssLeaf;
		if (name.find("cloth") != std::string::npos || name == "soft") return SssCloth;
		if (name.find("wax") != std::string::npos || name.find("candle") != std::string::npos) return SssWax;
		if (name.find("plastic") != std::string::npos) return SssPlastic;
		if (name.find("marble") != std::string::npos || name.find("jade") != std::string::npos) return SssMarble;
		if (name.find("snow") != std::string::npos || name.find("ice") != std::string::npos) return SssSnow;
		if (name.find("food") != std::string::npos || name.find("flesh") != std::string::npos || name.find("meat") != std::string::npos || name.find("creature") != std::string::npos) return SssFlesh;
		return SssNone;
	}

	struct Rule {
		std::string	Name;
		int			Metal = MetalGuess;
		float		Strength = 1.0f;		// the metal's strength (replaces [Shaders.PBR.Metal] World/FirstPerson for this texture)
		float		RoughMin = -1.0f;		// < 0: the global roughness (getRoughness)
		float		RoughMax = -1.0f;
		float		Reflections = 1.0f;		// metal's surroundings reflection, times [Shaders.PBR.Metal] Reflections
		float		Tint[3] = { 0.5f, 0.5f, 0.5f };	// DebugView colour
		bool		ReplaceAuthored = false;	// UNOFFICIAL 2026-11-05 authored=replace: the rule's roughness over the vanilla highlight data (Object.hlsl BridgeSetup)
		int			Sss = SssNone;			// UNOFFICIAL 2026-11-24 MaterialSSS Phase 1 profile (sss=<none|leaf|cloth|wax|marble|snow|flesh|plastic>)
	};

	// "Data\Textures\Weapons\Foo.DDS" -> "textures\weapons\foo.dds"
	inline std::string Normalize(const char* path) {
		std::string p(path ? path : "");
		for (char& c : p) c = (c == '/') ? '\\' : (char)tolower((unsigned char)c);
		const size_t data = p.find("data\\");
		if (data != std::string::npos && (data == 0 || p[data - 1] == '\\' || p[data - 1] == ':')) p.erase(0, data + 5);
		if (p.compare(0, 9, "textures\\") != 0) {
			const size_t t = p.find("\\textures\\");
			if (t != std::string::npos) p.erase(0, t + 1);
			else p.insert(0, "textures\\");
		}
		return p;
	}

	// Normalizes a NiGeometry mesh name for case-insensitive matching ("  Receiver:0 \r\n" -> "receiver:0").
	inline std::string NormalizeMeshName(const char* name) {
		if (!name || !name[0]) return {};
		std::string out;
		out.reserve(strlen(name));
		for (const char* p = name; *p; ++p) {
			const unsigned char c = (unsigned char)*p;
			out.push_back(c < 32u ? ' ' : (char)tolower(c));
		}
		size_t first = 0;
		while (first < out.size() && out[first] == ' ') ++first;
		size_t last = out.size();
		while (last > first && out[last - 1] == ' ') --last;
		return out.substr(first, last - first);
	}

	inline std::string MakeMeshKey(const std::string& normMesh, const std::string& normDiffuse) {
		std::string k;
		k.reserve(normMesh.size() + 1u + normDiffuse.size());
		k += normMesh;
		k.push_back('|');
		k += normDiffuse;
		return k;
	}

	// Quotes a token when writing materials.txt / materials.user.txt if it contains whitespace, quotes, or '#'.
	// Uses "" for a literal quote so Windows backslashes (including trailing '\' on folder paths) are always literal.
	inline std::string QuoteToken(const std::string& s) {
		bool needQuote = s.empty();
		for (unsigned char c : s) {
			if (isspace(c) || c == '"' || c == '#') { needQuote = true; break; }
		}
		if (!needQuote) return s;
		std::string out = "\"";
		for (char c : s) {
			if (c == '"') out += "\"\"";
			else out.push_back(c);
		}
		out.push_back('"');
		return out;
	}

	class Table {
	public:
		// Rule 0 is "no rule": Match returns 0 for anything the table does not cover.
		Table() {
			Rules.push_back(Rule());
			Rules[0].Name = "default";
			RuleSources.push_back(0u);
			Sources.push_back(std::string()); // SourceId 0 = unspecified
			BuildNameFlags();
		}

		// Returns false and fills Errors (one line each) for lines it could not read; good lines are kept.
		bool Load(const std::string& text, std::string& errors, const std::string& sourceLabel = "", int* outRulesAdded = nullptr) {
			*this = Table();
			return Append(text, errors, sourceLabel, outRulesAdded);
		}

		// Loads additional classes/rules on top of the current table (used for Overrides\*.txt and VegasShaders.materials.user.txt).
		// Each Append call increments the priority layer so later files (A -> Z -> user.txt) override earlier ones cleanly.
		bool Append(const std::string& text, std::string& errors, const std::string& sourceLabel = "", int* outRulesAdded = nullptr) {
			const uint16_t layer = NextLayer++;
			uint16_t srcId = 0u;
			if (!sourceLabel.empty()) {
				Sources.push_back(sourceLabel);
				srcId = (uint16_t)(Sources.size() - 1u);
			}
			bool ok = true;
			int added = 0;
			size_t start = 0;
			// Strip leading UTF-8 BOM (EF BB BF) so Notepad-saved override files parse line 1 cleanly.
			if (text.size() >= 3 &&
			    (unsigned char)text[0] == 0xEF &&
			    (unsigned char)text[1] == 0xBB &&
			    (unsigned char)text[2] == 0xBF) {
				start = 3;
			}
			int lineNumber = 0;
			while (start <= text.size()) {
				size_t end = text.find('\n', start);
				if (end == std::string::npos) end = text.size();
				std::string line = text.substr(start, end - start);
				start = end + 1;
				++lineNumber;
				std::vector<std::string> words = Split(line);
				if (words.empty()) {
					if (end == text.size()) break;
					continue;
				}
				std::string error;
				if (!ReadLine(words, layer, srcId, error)) {
					ok = false;
					char head[32];
					snprintf(head, sizeof(head), "line %d: ", lineNumber);
					errors += head + error + "\n";
				} else {
					++added;
				}
				if (end == text.size()) break;
			}
			if (outRulesAdded) *outRulesAdded = added;
			std::stable_sort(Folders.begin(), Folders.end(), [](const Prefix& a, const Prefix& b) {
				if (a.Path.size() != b.Path.size()) return a.Path.size() > b.Path.size();
				return a.Layer > b.Layer;
			});
			std::stable_sort(Keywords.begin(), Keywords.end(), [](const Word& a, const Word& b) { return a.Layer > b.Layer; });
			std::stable_sort(PathWords.begin(), PathWords.end(), [](const Word& a, const Word& b) { return a.Layer > b.Layer; });
			ClassGlass = FindClass("glass");
			ClassEnvMetal = FindClass("envmetal");
			ClassPaintedMetal = FindClass("paintedmetal");
			ClassSign = FindClass("sign");
			ClassMatte = FindClass("matte");
			ClassGlossy = FindClass("glossy");
			ClassLeather = FindClass("leather");
			BuildNameFlags();	// UNOFFICIAL 2026-11-30 (engine-cpu-2x): the class names are final here
			return ok;
		}

		static bool IsCanonicalRoot(const char* seg, size_t len) {
			static const char* const kRoots[] = {
				"architecture", "armor", "characters", "clothes", "clothing",
				"clutter", "creatures", "decals", "dungeons", "effects",
				"fonts", "furniture", "gore", "interface", "landscape",
				"outfits", "plants", "projectiles", "sky", "terminals",
				"trees", "vehicles", "weapons"
			};
			for (const char* r : kRoots) {
				if (std::strlen(r) == len && std::memcmp(seg, r, len) == 0) return true;
			}
			return false;
		}

		MatchResult MatchAfterStrips(const std::string& path) const {
			if (path.size() > 9 && path.compare(0, 9, "textures\\") == 0) {
				const size_t slash1 = path.find('\\', 9);
				if (slash1 != std::string::npos && !IsCanonicalRoot(path.data() + 9, slash1 - 9)) {
					size_t segStart = slash1 + 1;
					while (segStart < path.size()) {
						const size_t segEnd = path.find('\\', segStart);
						if (segEnd == std::string::npos) break;
						if (IsCanonicalRoot(path.data() + segStart, segEnd - segStart)) {
							const std::string trimmed = "textures\\" + path.substr(segStart);
							auto exactTrimmed = Files.find(trimmed);
							if (exactTrimmed != Files.end()) return { exactTrimmed->second, MatchKind::Exact };
							return MatchStrippedDetailed(trimmed);
						}
						segStart = segEnd + 1;
					}
				}
			}
			return MatchStrippedDetailed(path);
		}

		// Detailed match with rule index and specificity kind for a normalised path (Normalize).
		MatchResult MatchDetailed(const std::string& path) const {
			auto exact = Files.find(path);
			if (exact != Files.end()) return { exact->second, MatchKind::Exact };
			for (const std::string& s : Strips) {
				if (path.size() > s.size() && path.compare(0, s.size(), s) == 0) {
					const std::string stripped = "textures\\" + path.substr(s.size());
					auto exactStripped = Files.find(stripped);
					if (exactStripped != Files.end()) return { exactStripped->second, MatchKind::Exact };
					return MatchAfterStrips(stripped);
				}
			}
			return MatchAfterStrips(path);
		}

		bool HasMeshRules() const { return !Meshes.empty(); }
		size_t MeshRuleCount() const { return Meshes.size(); }

		// Fast pre-check so the hot render loop avoids normalizing diffuse paths when a mesh name has no rule.
		bool MightMatchMesh(const char* meshName) const {
			if (Meshes.empty() || !meshName || !meshName[0]) return false;
			const std::string normMesh = NormalizeMeshName(meshName);
			return !normMesh.empty() && MeshRuleNames.find(normMesh) != MeshRuleNames.end();
		}

		// Highest-priority per-mesh rule match: returns true if a mesh+<path> or mesh+* rule matched (outRule may be 0 for explicit "default").
		bool MatchMesh(const std::string& normPath, const char* meshName, int& outRule, bool* outWildcard = nullptr, uint16_t* outSourceId = nullptr) const {
			if (Meshes.empty() || !meshName || !meshName[0]) return false;
			const std::string normMesh = NormalizeMeshName(meshName);
			if (normMesh.empty() || MeshRuleNames.find(normMesh) == MeshRuleNames.end()) return false;
			if (!normPath.empty()) {
				const std::string k = MakeMeshKey(normMesh, normPath);
				auto it = Meshes.find(k);
				if (it != Meshes.end()) {
					outRule = it->second;
					if (outWildcard) *outWildcard = false;
					if (outSourceId) {
						auto sit = MeshSources.find(k);
						*outSourceId = (sit != MeshSources.end()) ? sit->second : 0u;
					}
					return true;
				}
			}
			const std::string wk = MakeMeshKey(normMesh, "*");
			auto anyIt = Meshes.find(wk);
			if (anyIt != Meshes.end()) {
				outRule = anyIt->second;
				if (outWildcard) *outWildcard = true;
				if (outSourceId) {
					auto sit = MeshSources.find(wk);
					*outSourceId = (sit != MeshSources.end()) ? sit->second : 0u;
				}
				return true;
			}
			return false;
		}

		MatchResult MatchDetailedWithMesh(const std::string& normPath, const char* meshName) const {
			int meshRule = 0;
			if (MatchMesh(normPath, meshName, meshRule))
				return { meshRule, MatchKind::MeshExact };
			return MatchDetailed(normPath);
		}

		// The rule for a normalised path (Normalize).
		int Match(const std::string& path) const { return MatchDetailed(path).Rule; }

		int FindClass(const char* name) const {
			if (!name || !name[0]) return 0;
			const int idx = Find(Lower(name));
			return idx > 0 ? idx : 0;
		}

		int MatchKeywordText(const char* text) const {
			if (!text || !text[0] || Keywords.empty()) return 0;
			const std::string low = Lower(text);
			return MatchWordList(low.c_str(), Keywords);
		}

		// UNOFFICIAL 2026-11-30 (engine-cpu-2x, the game's LeanHooks switch passed in as lean; this header reads no NVR globals): lean = the
		// class-name tests below from NameFlags, made from the same names when the table was built (they never change after Load), instead
		// of up to five string compares a call. The same answers; lean false (the default, the offline test) compares as before.
		int RefineWithMesh(MatchResult base, const MeshSignals& sig, const char** reasonOut = nullptr, int precomputedMeshRule = -1, bool lean = false) const {
			auto ret = [&](int rule, const char* reason) {
				if (reasonOut) *reasonOut = reason;
				return rule;
			};
			if (base.Kind == MatchKind::MeshExact || base.Kind == MatchKind::Exact || base.Kind == MatchKind::Final || sig.IsFaceGen || sig.IsHair || sig.IsEyeEnv || sig.IsDecal)
				return ret(base.Rule, nullptr);
			// Only BSSP_REFRACTION identifies dedicated glass by flag alone; FNV stamps BSSP_WINDOW_ENVIRONMENT_MAPPING
			// across entire merged building and corridor facades whose panes are masked by _m/alpha (glass textures match by name).
			if (sig.IsRefraction && ClassGlass > 0 && base.Rule != ClassGlass)
				return ret(ClassGlass, "refraction");
			if (!base.IsBroad())
				return ret(base.Rule, nullptr);

			// FNV modular NiTriShape names mirror the NIF kit filename (e.g. NVGS_GS_RmCorInWindowL01:2,
			// QuonsetHutINT01:0) rather than surface material tags, so never let MeshName override texture rules.
			(void)precomputedMeshRule;

			// Only refine broad metal-capable buckets (e.g. clutter, vehicle) on non-skinned meshes.
			// Never promote MetalOff classes, skinned actors/creatures, or unrecognised custom mod paths (base.Rule == 0).
			const bool metalCapableBucket = (base.Rule > 0 && Get(base.Rule).Metal != MetalOff);
			if (metalCapableBucket && !sig.IsSkinned && sig.HasEnvMap && sig.EnvMapScale >= 0.40f) {
				const bool strongEnv = (sig.HasEnvMask && sig.EnvMapScale >= 0.60f) || sig.EnvMapScale >= 0.90f || (sig.HasMaterial && sig.Glossiness >= 60.0f);
				if (strongEnv && ClassEnvMetal > 0) return ret(ClassEnvMetal, "env-metal");
				if (ClassPaintedMetal > 0) return ret(ClassPaintedMetal, "env-painted");
			}
			if (sig.IsEmissive && ClassSign > 0)
				return ret(ClassSign, "emissive");

			const std::string& bn = Get(base.Rule).Name;
			const unsigned char nameFlags = lean ? NameFlagsOf(base.Rule) : 0;	// UNOFFICIAL 2026-11-30 (engine-cpu-2x): see above
			const bool genericBucket = lean ? (base.Rule == 0 || (nameFlags & kNameGeneric) != 0) :
				(base.Rule == 0 || bn == "building" || bn == "interior" || bn == "clutter" || bn == "furniture");
			if (genericBucket) {
				if ((!sig.HasSpecular || (sig.HasMaterial && sig.SpecularLuma < 0.04f)) && ClassMatte > 0)
					return ret(ClassMatte, "no-spec");
				if (sig.HasMaterial && sig.HasSpecular && sig.SpecularLuma >= 0.15f && sig.Glossiness >= 65.0f && ClassGlossy > 0)
					return ret(ClassGlossy, "high-gloss");
				if (sig.HasMaterial && sig.Glossiness > 0.0f && sig.Glossiness <= 14.0f &&
					(lean ? (base.Rule == 0 || (nameFlags & kNameBuildingInterior) != 0) : (base.Rule == 0 || bn == "building" || bn == "interior")) && ClassMatte > 0)
					return ret(ClassMatte, "low-gloss");
			} else if ((lean ? (nameFlags & kNameClothing) != 0 : bn == "clothing") && sig.HasMaterial && sig.HasSpecular && sig.SpecularLuma >= 0.12f) {
				if (sig.Glossiness >= 65.0f && ClassGlossy > 0)
					return ret(ClassGlossy, "clothing-gloss");
				if (sig.Glossiness >= 28.0f && ClassLeather > 0)
					return ret(ClassLeather, "clothing-leather");
			}
			return ret(base.Rule, nullptr);
		}

		int Resolve(const std::string& path, const MeshSignals& sig, const char** reasonOut = nullptr) const {
			return RefineWithMesh(MatchDetailedWithMesh(path, sig.MeshName), sig, reasonOut);
		}

		const std::string& SourceName(uint16_t srcId) const {
			static const std::string kEmpty;
			return (srcId < Sources.size()) ? Sources[srcId] : kEmpty;
		}

		// Human-readable trace of why a surface resolved to its class (for Material Editor inspector HUD).
		std::string DescribeMatch(const std::string& normPath, const MeshSignals& sig, int* outRule = nullptr, MatchKind* outKind = nullptr) const {
			std::string trace;
			MatchResult base = { 0, MatchKind::None };
			uint16_t matchSrcId = 0u;
			int meshRule = 0;
			bool meshWild = false;
			if (MatchMesh(normPath, sig.MeshName, meshRule, &meshWild, &matchSrcId)) {
				base = { meshRule, MatchKind::MeshExact };
				trace = meshWild ? "mesh rule (any texture)" : "mesh rule (exact mesh + texture)";
			} else {
				base = MatchDetailedTrace(normPath, trace, &matchSrcId);
			}
			const char* signalReason = nullptr;
			const int finalRule = RefineWithMesh(base, sig, &signalReason);
			if (outRule) *outRule = finalRule;
			if (outKind) *outKind = base.Kind;

			std::string out;
			if (signalReason) {
				if (trace.empty() || base.Kind == MatchKind::None) out = std::string("mesh signal (") + signalReason + ")";
				else out = trace + " -> mesh signal (" + signalReason + ")";
			} else {
				out = trace.empty() ? "no rule (default)" : trace;
			}

			// Append source provenance for override/user files so multi-file conflicts are transparent in Paint Mode.
			const std::string& mSrc = SourceName(matchSrcId);
			if (!mSrc.empty() && mSrc != "VegasShaders.materials.txt") {
				out += " [" + mSrc + "]";
			}
			if (finalRule > 0 && (size_t)finalRule < RuleSources.size()) {
				const uint16_t cSrcId = RuleSources[(size_t)finalRule];
				const std::string& cSrc = SourceName(cSrcId);
				if (!cSrc.empty() && cSrc != "VegasShaders.materials.txt" && cSrc != mSrc) {
					out += " (class: " + cSrc + ")";
				}
			}
			return out;
		}

		const Rule& Get(int index) const { return Rules[index >= 0 && index < (int)Rules.size() ? index : 0]; }
		const std::vector<Rule>& AllRules() const { return Rules; }
		int Count() const { return (int)Rules.size(); }
		bool Empty() const { return Meshes.empty() && Files.empty() && Folders.empty() && Keywords.empty() && PathWords.empty(); }

	private:
		struct Prefix { std::string Path; int RuleIndex; bool Final; bool Fallback; uint16_t Layer = 0; uint16_t SourceId = 0; };
		struct Word { std::string Text; std::vector<std::string> Not; int RuleIndex; uint16_t Layer = 0; uint16_t SourceId = 0; };

		uint16_t								NextLayer = 0u;
		std::vector<std::string>				Sources;
		std::vector<Rule>						Rules;
		std::vector<uint16_t>					RuleSources;
		std::unordered_map<std::string, int>	Meshes;
		std::unordered_map<std::string, uint16_t> MeshSources;
		std::unordered_set<std::string>			MeshRuleNames;
		std::unordered_map<std::string, int>	Files;
		std::unordered_map<std::string, uint16_t> FileSources;
		std::vector<Prefix>						Folders;
		std::vector<Word>						Keywords;
		std::vector<Word>						PathWords;
		std::vector<std::string>				Strips;
		int ClassGlass = 0, ClassEnvMetal = 0, ClassPaintedMetal = 0, ClassSign = 0, ClassMatte = 0, ClassGlossy = 0, ClassLeather = 0;

		// UNOFFICIAL 2026-11-30 (engine-cpu-2x): RefineWithMesh's class-name tests per rule, made by the constructor and at the end of Load
		// (Load starts from a fresh Table, whose copy is rebuilt here once its class lines are read). Indexed as Get indexes Rules.
		enum : unsigned char { kNameGeneric = 1, kNameBuildingInterior = 2, kNameClothing = 4 };
		std::vector<unsigned char>				NameFlags;
		void BuildNameFlags() {
			NameFlags.assign(Rules.size(), 0);
			for (size_t i = 0; i < Rules.size(); ++i) {
				const std::string& n = Rules[i].Name;
				if (n == "building" || n == "interior" || n == "clutter" || n == "furniture") NameFlags[i] |= kNameGeneric;
				if (n == "building" || n == "interior") NameFlags[i] |= kNameBuildingInterior;
				if (n == "clothing") NameFlags[i] |= kNameClothing;
			}
		}
		unsigned char NameFlagsOf(int index) const { return NameFlags[index >= 0 && index < (int)NameFlags.size() ? index : 0]; }

		static int MatchWordList(const char* text, const std::vector<Word>& words, const Word** outWord = nullptr) {
			for (const Word& k : words) {
				if (!strstr(text, k.Text.c_str())) continue;
				bool excluded = false;
				for (const std::string& n : k.Not) if (strstr(text, n.c_str())) { excluded = true; break; }
				if (!excluded) {
					if (outWord) *outWord = &k;
					return k.RuleIndex;
				}
			}
			return 0;
		}

		MatchResult MatchStrippedDetailed(const std::string& path, std::string* outTrace = nullptr, uint16_t* outSourceId = nullptr) const {
			for (const Prefix& f : Folders)
				if (f.Final && path.compare(0, f.Path.size(), f.Path) == 0) {
					if (outTrace) *outTrace = "final folder (" + f.Path + ")";
					if (outSourceId) *outSourceId = f.SourceId;
					return { f.RuleIndex, MatchKind::Final };
				}
			const size_t slash = path.rfind('\\');
			const char* name = path.c_str() + (slash == std::string::npos ? 0 : slash + 1);
			const Word* hitWord = nullptr;
			if (const int kw = MatchWordList(name, Keywords, &hitWord)) {
				if (outTrace && hitWord) *outTrace = "keyword (\"" + hitWord->Text + "\")";
				if (outSourceId && hitWord) *outSourceId = hitWord->SourceId;
				return { kw, MatchKind::Keyword };
			}
			for (const Prefix& f : Folders)
				if (!f.Final && !f.Fallback && path.compare(0, f.Path.size(), f.Path) == 0) {
					if (outTrace) *outTrace = "folder (" + f.Path + ")";
					if (outSourceId) *outSourceId = f.SourceId;
					return { f.RuleIndex, MatchKind::Folder };
				}
			if (!PathWords.empty() && slash != std::string::npos) {
				const size_t start = path.compare(0, 9, "textures\\") == 0 ? 9 : 0;
				if (slash + 1 > start) {
					const std::string dirPortion = path.substr(start, slash + 1 - start);
					hitWord = nullptr;
					if (const int pw = MatchWordList(dirPortion.c_str(), PathWords, &hitWord)) {
						if (outTrace && hitWord) *outTrace = "pathword (\"" + hitWord->Text + "\")";
						if (outSourceId && hitWord) *outSourceId = hitWord->SourceId;
						return { pw, MatchKind::PathWord };
					}
				}
			}
			for (const Prefix& f : Folders)
				if (f.Fallback && path.compare(0, f.Path.size(), f.Path) == 0) {
					if (outTrace) *outTrace = "fallback folder (" + f.Path + ")";
					if (outSourceId) *outSourceId = f.SourceId;
					return { f.RuleIndex, MatchKind::Fallback };
				}
			if (outTrace) *outTrace = "no rule (default)";
			if (outSourceId) *outSourceId = 0u;
			return { 0, MatchKind::None };
		}

		uint16_t FileSourceOf(const std::string& key) const {
			auto it = FileSources.find(key);
			return it != FileSources.end() ? it->second : 0u;
		}

		MatchResult MatchAfterStripsTrace(const std::string& path, std::string& outTrace, uint16_t* outSourceId = nullptr) const {
			if (path.size() > 9 && path.compare(0, 9, "textures\\") == 0) {
				const size_t slash1 = path.find('\\', 9);
				if (slash1 != std::string::npos && !IsCanonicalRoot(path.data() + 9, slash1 - 9)) {
					size_t segStart = slash1 + 1;
					while (segStart < path.size()) {
						const size_t segEnd = path.find('\\', segStart);
						if (segEnd == std::string::npos) break;
						if (IsCanonicalRoot(path.data() + segStart, segEnd - segStart)) {
							const std::string trimmed = "textures\\" + path.substr(segStart);
							auto exactTrimmed = Files.find(trimmed);
							if (exactTrimmed != Files.end()) {
								outTrace = "file rule (trimmed path)";
								if (outSourceId) *outSourceId = FileSourceOf(trimmed);
								return { exactTrimmed->second, MatchKind::Exact };
							}
							return MatchStrippedDetailed(trimmed, &outTrace, outSourceId);
						}
						segStart = segEnd + 1;
					}
				}
			}
			return MatchStrippedDetailed(path, &outTrace, outSourceId);
		}

		MatchResult MatchDetailedTrace(const std::string& path, std::string& outTrace, uint16_t* outSourceId = nullptr) const {
			auto exact = Files.find(path);
			if (exact != Files.end()) {
				outTrace = "file rule (exact texture)";
				if (outSourceId) *outSourceId = FileSourceOf(path);
				return { exact->second, MatchKind::Exact };
			}
			for (const std::string& s : Strips) {
				if (path.size() > s.size() && path.compare(0, s.size(), s) == 0) {
					const std::string stripped = "textures\\" + path.substr(s.size());
					auto exactStripped = Files.find(stripped);
					if (exactStripped != Files.end()) {
						outTrace = "file rule (stripped path)";
						if (outSourceId) *outSourceId = FileSourceOf(stripped);
						return { exactStripped->second, MatchKind::Exact };
					}
					return MatchAfterStripsTrace(stripped, outTrace, outSourceId);
				}
			}
			return MatchAfterStripsTrace(path, outTrace, outSourceId);
		}

		static std::vector<std::string> Split(const std::string& line) {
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

		static std::string Lower(std::string s) {
			for (char& c : s) c = (char)tolower((unsigned char)c);
			return s;
		}

		int Find(const std::string& name) const {
			for (int i = 0; i < (int)Rules.size(); ++i) if (Rules[i].Name == name) return i;
			return -1;
		}

		static bool Number(const std::string& s, float& out) {
			char* end = nullptr;
			out = (float)strtod(s.c_str(), &end);
			return end && end != s.c_str() && *end == 0;
		}

		bool ReadLine(const std::vector<std::string>& words, uint16_t layer, uint16_t srcId, std::string& error) {
			const std::string kind = Lower(words[0]);
			if (kind == "class") {
				if (words.size() < 2) { error = "class without a name"; return false; }
				const std::string cname = Lower(words[1]);
				if (cname == "default") { error = "\"default\" is the built-in no-rule class"; return false; }
				// Partial class merging: redefining an existing class starts from its current properties so 1-key overrides work cleanly.
				const int existing = Find(cname);
				Rule rule = (existing >= 0) ? Rules[existing] : Rule();
				rule.Name = cname;
				bool explicitSss = false;
				for (size_t i = 2; i < words.size(); ++i) {
					const std::string w = Lower(words[i]);
					const size_t eq = w.find('=');
					if (eq == std::string::npos) { error = "expected key=value, got " + w; return false; }
					const std::string key = w.substr(0, eq), value = w.substr(eq + 1);
					if (key == "metal") {
						if (value == "off") rule.Metal = MetalOff;
						else if (value == "guess") rule.Metal = MetalGuess;
						else if (value == "mask") rule.Metal = MetalMask;
						else if (value == "full") rule.Metal = MetalFull;
						else { error = "metal must be off, guess, mask or full"; return false; }
					}
					else if (key == "sss") {
						explicitSss = true;
						if (value == "none" || value == "off") rule.Sss = SssNone;
						else if (value == "leaf" || value == "plant" || value == "foliage") rule.Sss = SssLeaf;
						else if (value == "cloth") rule.Sss = SssCloth;
						else if (value == "wax") rule.Sss = SssWax;
						else if (value == "marble") rule.Sss = SssMarble;
						else if (value == "snow" || value == "ice") rule.Sss = SssSnow;
						else if (value == "flesh" || value == "food") rule.Sss = SssFlesh;
						else if (value == "plastic") rule.Sss = SssPlastic;
						else { error = "sss must be none, leaf, cloth, wax, marble, snow, flesh or plastic"; return false; }
					}
					else if (key == "strength") { if (!Number(value, rule.Strength)) { error = "bad strength"; return false; } }
					else if (key == "reflections") { if (!Number(value, rule.Reflections)) { error = "bad reflections"; return false; } }
					else if (key == "rough") {
						const size_t dash = value.find('-', 1);
						if (dash == std::string::npos || !Number(value.substr(0, dash), rule.RoughMin) || !Number(value.substr(dash + 1), rule.RoughMax)) {
							error = "rough must be <min>-<max>"; return false;
						}
					}
					else if (key == "authored") {
						if (value == "keep") rule.ReplaceAuthored = false;
						else if (value == "replace") rule.ReplaceAuthored = true;
						else { error = "authored must be keep or replace"; return false; }
					}
					else if (key == "tint") {
						float t[3];
						size_t a = value.find(','), b = a == std::string::npos ? a : value.find(',', a + 1);
						if (b == std::string::npos || !Number(value.substr(0, a), t[0]) || !Number(value.substr(a + 1, b - a - 1), t[1]) || !Number(value.substr(b + 1), t[2])) {
							error = "tint must be <r>,<g>,<b>"; return false;
						}
						for (int c = 0; c < 3; ++c) rule.Tint[c] = t[c];
					}
					else { error = "unknown key " + key; return false; }
				}
				rule.Strength = std::clamp(rule.Strength, 0.0f, 1.0f);
				rule.Reflections = std::clamp(rule.Reflections, 0.0f, 4.0f);
				if (rule.RoughMin >= 0.0f) {
					rule.RoughMin = std::clamp(rule.RoughMin, 0.02f, 1.0f);
					rule.RoughMax = std::clamp(rule.RoughMax, rule.RoughMin, 1.0f);
				}
				if (existing < 0 && !explicitSss) rule.Sss = InferSssFromClass(rule.Name);
				if (existing >= 0) {
					Rules[existing] = rule;
					RuleSources[existing] = srcId;
				} else {
					Rules.push_back(rule);
					RuleSources.push_back(srcId);
				}
				return true;
			}
			if (kind == "strip") {
				if (words.size() != 2) { error = "strip takes one folder"; return false; }
				std::string p = Normalize(words[1].c_str());
				if (p.back() != '\\') p += '\\';
				if (std::find(Strips.begin(), Strips.end(), p) == Strips.end()) Strips.push_back(p);
				return true;
			}
			if (kind == "mesh") {
				if (words.size() != 4) { error = "mesh expects: mesh <meshName> <path|*> <class>"; return false; }
				const std::string normMesh = NormalizeMeshName(words[1].c_str());
				if (normMesh.empty()) { error = "mesh without a mesh name"; return false; }
				const std::string texTok = (words[2] == "*") ? std::string("*") : Normalize(words[2].c_str());
				const std::string className = Lower(words[3]);
				const int rule = className == "default" ? 0 : Find(className);
				if (rule < 0) { error = "unknown class " + className + " (define it with a class line first)"; return false; }
				const std::string mkey = MakeMeshKey(normMesh, texTok);
				Meshes[mkey] = rule;
				if (srcId) MeshSources[mkey] = srcId;
				else MeshSources.erase(mkey);
				MeshRuleNames.insert(normMesh);
				return true;
			}
			if (kind == "folder" || kind == "keyword" || kind == "pathword" || kind == "file") {
				if (words.size() < 3) { error = kind + " needs a path or word and a class"; return false; }
				const std::string className = Lower(words[2]);
				const int rule = className == "default" ? 0 : Find(className);
				if (rule < 0) { error = "unknown class " + className + " (define it with a class line first)"; return false; }
				if (kind == "file") {
					if (words.size() > 3) { error = "file takes no options"; return false; }
					const std::string fkey = Normalize(words[1].c_str());
					Files[fkey] = rule;
					if (srcId) FileSources[fkey] = srcId;
					else FileSources.erase(fkey);
					return true;
				}
				if (kind == "folder") {
					std::string p = Normalize(words[1].c_str());
					if (p.empty() || p.back() != '\\') p += '\\';
					bool final = false, fallback = false;
					for (size_t i = 3; i < words.size(); ++i) {
						const std::string opt = Lower(words[i]);
						if (opt == "final") final = true;
						else if (opt == "fallback") fallback = true;
						else { error = "unknown folder option " + words[i]; return false; }
					}
					const Prefix entry = { p, rule, final, final ? false : fallback, layer, srcId };
					for (Prefix& existing : Folders) {
						if (existing.Path == p) {
							existing = entry;
							return true;
						}
					}
					Folders.push_back(entry);
					return true;
				}
				Word k;
				k.Text = Lower(words[1]);
				k.RuleIndex = rule;
				k.Layer = layer;
				k.SourceId = srcId;
				for (size_t i = 3; i < words.size(); ++i) {
					const std::string w = Lower(words[i]);
					if (w.compare(0, 4, "not=") != 0) { error = "unknown " + kind + " option " + w; return false; }
					std::string list = w.substr(4);
					size_t s = 0;
					while (s <= list.size()) {
						size_t e = list.find(',', s);
						if (e == std::string::npos) e = list.size();
						if (e > s) k.Not.push_back(list.substr(s, e - s));
						s = e + 1;
					}
				}
				auto& dstList = (kind == "pathword") ? PathWords : Keywords;
				for (Word& existing : dstList) {
					if (existing.Text == k.Text && (existing.Not == k.Not || k.Layer > existing.Layer)) {
						existing = std::move(k);
						return true;
					}
				}
				dstList.push_back(std::move(k));
				return true;
			}
			error = "unknown line type " + words[0];
			return false;
		}
	};
}
