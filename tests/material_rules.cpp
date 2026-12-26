// Offline check of the material rules (src/core/MaterialRules.h, resource/VegasShaders.materials.txt).
//   material_rules.exe <materials.txt> [textures.txt]
// Always: the table loads without errors and the known cases below land where they should (exit 1 if not).
// With a texture list (tools/material-rules/list_textures.py output): class counts over the colour textures, plus up to
// 20 evenly spread members of each class, to look for wrong classifications by eye.
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>

#include "../src/core/MaterialRules.h"

static int failures = 0;

static void Expect(const MaterialRules::Table& table, const char* path, const char* expected) {
	const std::string got = table.Get(table.Match(MaterialRules::Normalize(path))).Name;
	if (got != expected) {
		printf("FAIL %s -> %s (expected %s)\n", path, got.c_str(), expected);
		++failures;
	}
}

static void ExpectResolved(const MaterialRules::Table& table, const char* path, const MaterialRules::MeshSignals& sig, const char* expected, const char* label) {
	const char* reason = nullptr;
	const std::string got = table.Get(table.Resolve(MaterialRules::Normalize(path), sig, &reason)).Name;
	if (got != expected) {
		printf("FAIL [%s] %s -> %s (expected %s, reason=%s)\n", label, path, got.c_str(), expected, reason ? reason : "none");
		++failures;
	}
}

static bool IsColourTexture(const std::string& p) {
	static const char* const suffixes[] = { "_n.dds", "_m.dds", "_g.dds", "_em.dds", "_s.dds", "_h.dds", "_e.dds", "_p.dds", "_sk.dds", "_hl.dds" };
	for (const char* s : suffixes) {
		const size_t n = strlen(s);
		if (p.size() >= n && p.compare(p.size() - n, n, s) == 0) return false;
	}
	return p.find("\\interface\\") == std::string::npos && p.find("\\lod\\") == std::string::npos;
}

int main(int argc, char** argv) {
	if (argc < 2) { printf("usage: material_rules <materials.txt> [textures.txt]\n"); return 2; }
	std::ifstream in(argv[1], std::ios::binary);
	if (!in) { printf("cannot read %s\n", argv[1]); return 2; }
	std::stringstream text;
	text << in.rdbuf();
	MaterialRules::Table table;
	std::string errors;
	if (!table.Load(text.str(), errors)) { printf("TABLE ERRORS:\n%s", errors.c_str()); ++failures; }

	// Normalisation.
	if (MaterialRules::Normalize("Data\\Textures\\Weapons\\Foo.DDS") != "textures\\weapons\\foo.dds") { printf("FAIL normalise 1\n"); ++failures; }
	if (MaterialRules::Normalize("weapons/foo.dds") != "textures\\weapons\\foo.dds") { printf("FAIL normalise 2\n"); ++failures; }
	if (MaterialRules::Normalize("C:\\Games\\FNV\\Data\\textures\\a.dds") != "textures\\a.dds") { printf("FAIL normalise 3\n"); ++failures; }

	// Known cases (the plan's false positives among them).
	Expect(table, "textures\\weapons\\2handrifle\\huntingrifle.dds", "gun");
	Expect(table, "textures\\weapons\\2handlauncher\\1stpersonrockitlauncher.dds", "gun");
	Expect(table, "textures\\weapons\\1handmelee\\machete.dds", "blade");
	Expect(table, "textures\\projectiles\\projectilebullet.dds", "default");
	Expect(table, "textures\\characters\\hair\\hairgreasy.dds", "default");
	Expect(table, "textures\\characters\\male\\upperbodymale.dds", "default");
	Expect(table, "textures\\interface\\icons\\metal.dds", "default");
	Expect(table, "textures\\landscape\\plants\\nvgoldfingerbananafrond.dds", "plant");
	Expect(table, "textures\\clutter\\neon\\neonironsights.dds", "sign");
	Expect(table, "textures\\architecture\\strip\\stripchrome01.dds", "chrome");
	Expect(table, "textures\\architecture\\barn\\barnwood01.dds", "wood");
	Expect(table, "textures\\architecture\\whatever\\wall01.dds", "building");
	Expect(table, "textures\\dungeons\\vault\\vaultwall01.dds", "interiormetal");
	Expect(table, "textures\\armor\\powerarmor\\t45d.dds", "armourmetal");
	Expect(table, "textures\\armor\\leathergear\\leatherjacket.dds", "leather");
	Expect(table, "textures\\nvdlc03\\weapons\\x\\gun.dds", "gun");
	Expect(table, "textures\\dlcanch\\clutter\\box.dds", "clutter");
	Expect(table, "textures\\nvdlc01\\interface\\metal.dds", "default");
	Expect(table, "textures\\clutter\\glassesblackrimmed.dds", "glass");
	Expect(table, "textures\\effects\\fxglassspray01.dds", "default");
	Expect(table, "textures\\landscape\\lod\\anything.dds", "default");
	Expect(table, "textures\\somemod\\unknownthing.dds", "default");

	// Pathword classification on modded/custom paths.
	Expect(table, "textures\\nmc\\metal\\wall01.dds", "metal");
	Expect(table, "textures\\ojobueno\\ceramic\\basin01.dds", "ceramic");
	Expect(table, "textures\\mycustommod\\wood_props\\beam02.dds", "wood");
	Expect(table, "textures\\architecture\\strip\\glass\\pane01.dds", "glass");
	Expect(table, "textures\\custom\\carpet_pack\\floor01.dds", "soft");

	// Keyword false-positive guards & new material classes.
	Expect(table, "textures\\clutter\\painting01.dds", "clutter");
	Expect(table, "textures\\architecture\\eventhall.dds", "building");
	Expect(table, "textures\\architecture\\safety01.dds", "building");
	Expect(table, "textures\\architecture\\hollywood01.dds", "building");
	Expect(table, "textures\\clutter\\bottlecap01.dds", "metal");
	Expect(table, "textures\\clutter\\metalplate01.dds", "metal");
	Expect(table, "textures\\clutter\\woodbarrel01.dds", "wood");
	Expect(table, "textures\\architecture\\chainlink01.dds", "metal");
	Expect(table, "textures\\architecture\\corrugatedsiding01.dds", "corrugated");
	Expect(table, "textures\\architecture\\linoleumtile01.dds", "linoleum");
	Expect(table, "textures\\furniture\\mahoganydesk01.dds", "polishedwood");
	Expect(table, "textures\\clutter\\dumpster01.dds", "paintedmetal");

	// Live mesh/shader metadata fusion tests.
	{
		// BSSP_WINDOW_ENVIRONMENT_MAPPING is stamped on merged building facades with _m masks; never force glass from it.
		MaterialRules::MeshSignals sig;
		sig.IsWindowEnv = true;
		ExpectResolved(table, "textures\\architecture\\generic\\ApartmentPre01gla.dds", sig, "building", "window-env-kept");
	}
	{
		MaterialRules::MeshSignals sig;
		sig.IsRefraction = true;
		ExpectResolved(table, "textures\\somemod\\opaque_thing.dds", sig, "glass", "refraction");
	}
	{
		MaterialRules::MeshSignals sig;
		sig.HasEnvMap = true;
		sig.HasEnvMask = true;
		sig.EnvMapScale = 0.6f;
		// MetalOff classes (building) must NOT be hijacked into envmetal by modded NIF HasEnvMap flags.
		ExpectResolved(table, "textures\\architecture\\whatever\\panel01.dds", sig, "building", "non-metal-kept");
		ExpectResolved(table, "textures\\clutter\\whatever\\panel01.dds", sig, "envmetal", "env-mask");
	}
	{
		MaterialRules::MeshSignals sig;
		sig.HasEnvMap = true;
		sig.EnvMapScale = 0.45f;
		ExpectResolved(table, "textures\\somemod\\locker_panel.dds", sig, "paintedmetal", "keyword-locker");
		ExpectResolved(table, "textures\\clutter\\whatever\\box01.dds", sig, "paintedmetal", "env-moderate-clutter");
		sig.EnvMapScale = 0.8f;
		ExpectResolved(table, "textures\\somemod\\custom_panel.dds", sig, "default", "unruled-mod-kept");
	}
	{
		MaterialRules::MeshSignals sig;
		sig.IsFaceGen = true;
		sig.HasEnvMap = true;
		sig.EnvMapScale = 1.0f;
		ExpectResolved(table, "textures\\somemod\\npc_head.dds", sig, "default", "facegen-guard");
	}
	{
		MaterialRules::MeshSignals sig;
		sig.IsHair = true;
		sig.HasEnvMap = true;
		sig.EnvMapScale = 1.0f;
		ExpectResolved(table, "textures\\somemod\\npc_hair.dds", sig, "default", "hair-guard");
	}
	{
		MaterialRules::MeshSignals sig;
		sig.IsEyeEnv = true;
		sig.HasEnvMap = true;
		sig.EnvMapScale = 1.0f;
		ExpectResolved(table, "textures\\somemod\\npc_eye.dds", sig, "default", "eye-guard");
	}
	{
		MaterialRules::MeshSignals sig;
		sig.IsEmissive = true;
		ExpectResolved(table, "textures\\somemod\\display_panel.dds", sig, "sign", "emissive");
	}
	{
		MaterialRules::MeshSignals sig;
		sig.HasSpecular = false;
		ExpectResolved(table, "textures\\somemod\\chalk_wall.dds", sig, "matte", "no-spec");
	}
	{
		MaterialRules::MeshSignals sig;
		sig.HasSpecular = true;
		sig.HasMaterial = true;
		sig.SpecularLuma = 0.5f;
		sig.Glossiness = 80.0f;
		ExpectResolved(table, "textures\\somemod\\lacquer_case.dds", sig, "glossy", "high-gloss");
	}
	{
		// Modular room/interior NiTriShapes inherit NIF filenames (*Window*, *INT*); MeshName must not override textures.
		MaterialRules::MeshSignals sig;
		sig.MeshName = "NVGS_GS_RmCorInWindowL01:2";
		ExpectResolved(table, "textures\\dungeons\\nv_goodsprings\\NVStore_ceiling.dds", sig, "interior", "mesh-kit-window-ignored");
		sig.MeshName = "QuonsetHutINT01:0";
		ExpectResolved(table, "textures\\dungeons\\generic\\wall01.dds", sig, "interior", "mesh-kit-int-ignored");
	}
	{
		// Explicit path keyword must NOT be overridden by env-map/gloss metadata.
		MaterialRules::MeshSignals sig;
		sig.HasEnvMap = true;
		sig.HasEnvMask = true;
		sig.EnvMapScale = 1.0f;
		sig.HasMaterial = true;
		sig.Glossiness = 90.0f;
		sig.SpecularLuma = 0.8f;
		ExpectResolved(table, "textures\\architecture\\barn\\barnwood01.dds", sig, "wood", "keyword-kept");
	}
	{
		MaterialRules::MeshSignals sig;
		sig.HasEnvMap = true;
		sig.HasEnvMask = true;
		sig.EnvMapScale = 0.9f;
		ExpectResolved(table, "textures\\armor\\vaultsuit01\\sleeve.dds", sig, "clothing", "clothing-non-metal");
		ExpectResolved(table, "textures\\nvdlcpre3\\weapons\\2handrifle\\1stpersoncaravanshotgun.dds", sig, "gun", "nvdlcpre3-strip");
		ExpectResolved(table, "textures\\Sneeze\\architecture\\goodsprings\\soffit01_d.dds", sig, "building", "autostrip-soffit");
		ExpectResolved(table, "textures\\Bale\\clutter\\woodcrate\\crate01.dds", sig, "wood", "autostrip-crate");
		ExpectResolved(table, "textures\\Bale\\nvdlcpre3\\weapons\\2handrifle\\caravan.dds", sig, "gun", "autostrip-2level");
	}
	{
		MaterialRules::MeshSignals sig;
		ExpectResolved(table, "textures\\vehicles\\MobileHome02NV.dds", sig, "wood", "porch-planks-override");
		ExpectResolved(table, "textures\\drestupido\\clutter\\farm\\windmill01_d.dds", sig, "clutter", "windmill-wood-tower");
		ExpectResolved(table, "textures\\furniture\\dinerbooth01.dds", sig, "furniture", "booth-not-boot");
		ExpectResolved(table, "textures\\creatures\\securitron\\voicemask.dds", sig, "robot", "voicemask-not-ice");
		ExpectResolved(table, "textures\\trees\\leaves\\pineleaves01.dds", sig, "plant", "pineleaves-plant");
		ExpectResolved(table, "textures\\architecture\\urban\\bldgcorner01window.dds", sig, "building", "bldgcorner-not-glass");
		ExpectResolved(table, "textures\\clutter\\chest\\vbabyroomchestinside01.dds", sig, "clutter", "chestinside-not-tin");

		sig.HasEnvMap = true;
		sig.HasEnvMask = true;
		sig.EnvMapScale = 1.0f;
		ExpectResolved(table, "textures\\drestupido\\clutter\\farm\\windmill02_d.dds", sig, "envmetal", "windmill-metal-blades");
		sig.IsSkinned = true;
		ExpectResolved(table, "textures\\bale\\radscorps\\base\\base.dds", sig, "creature", "radscorpion-skinned-creature");
	}

	// Phase 1: overlay Append, per-mesh rules (including spaces + wildcard + default), folder override, DescribeMatch, quoted paths.
	{
		MaterialRules::Table overlay = table;
		std::string overlayErrs;
		const std::string userTxt =
			"# User overlay test\n"
			"class mycustommetal metal=full strength=0.95 rough=0.10-0.25 reflections=1.30 tint=0.2,0.9,1.0 authored=replace\n"
			"file \"textures\\my mod\\gun metal.dds\" mycustommetal\n"
			"mesh \"AR15 Receiver:0\" textures\\weapons\\2handrifle\\huntingrifle.dds chrome\n"
			"mesh \"AR15 Grip:1\" textures\\weapons\\2handrifle\\huntingrifle.dds wood\n"
			"mesh \"Reset Mesh:0\" textures\\weapons\\2handrifle\\huntingrifle.dds default\n"
			"mesh \"Wildcard Prop:2\" * glass\n"
			"folder textures\\somemod\\custompack\\ metal final\n"
			"folder " + MaterialRules::QuoteToken("textures\\my mod\\folder with spaces\\") + " chrome final\n"
			"mesh " + MaterialRules::QuoteToken("Space Mesh:3") + " " + MaterialRules::QuoteToken("textures\\my mod\\gun metal.dds") + " brass\n";
		// Define brass before using it via Append (separate call tests multi-overlay ordering too).
		if (!overlay.Append("class brass metal=full strength=0.95 rough=0.18-0.38 reflections=1.15 tint=0.9,0.75,0.2\n", overlayErrs)) {
			printf("FAIL brass class Append errors: %s\n", overlayErrs.c_str());
			++failures;
		}
		if (!overlay.Append(userTxt, overlayErrs)) {
			printf("FAIL overlay Append errors: %s\n", overlayErrs.c_str());
			++failures;
		}
		Expect(overlay, "textures\\my mod\\gun metal.dds", "mycustommetal");
		Expect(overlay, "textures\\somemod\\custompack\\whatever_wood.dds", "metal");
		Expect(overlay, "textures\\my mod\\folder with spaces\\wood_crate.dds", "chrome");

		MaterialRules::MeshSignals sig;
		sig.MeshName = "Space Mesh:3";
		ExpectResolved(overlay, "textures\\my mod\\gun metal.dds", sig, "brass", "mesh-quoted-spaces");
		sig.MeshName = "AR15 Receiver:0";
		ExpectResolved(overlay, "textures\\weapons\\2handrifle\\huntingrifle.dds", sig, "chrome", "mesh-exact-receiver");
		sig.MeshName = "AR15 Grip:1";
		ExpectResolved(overlay, "textures\\weapons\\2handrifle\\huntingrifle.dds", sig, "wood", "mesh-exact-grip");
		sig.MeshName = "Reset Mesh:0";
		ExpectResolved(overlay, "textures\\weapons\\2handrifle\\huntingrifle.dds", sig, "default", "mesh-exact-default");
		sig.MeshName = "Other Mesh:0";
		ExpectResolved(overlay, "textures\\weapons\\2handrifle\\huntingrifle.dds", sig, "gun", "mesh-unmatched-keeps-folder");
		sig.MeshName = "Wildcard Prop:2";
		ExpectResolved(overlay, "textures\\architecture\\barn\\barnwood01.dds", sig, "glass", "mesh-wildcard");

		// Explicit mesh rule beats refraction signal.
		sig.MeshName = "AR15 Grip:1";
		sig.IsRefraction = true;
		ExpectResolved(overlay, "textures\\weapons\\2handrifle\\huntingrifle.dds", sig, "wood", "mesh-beats-refraction");

		// DescribeMatch returns non-empty trace.
		int tracedRule = -1;
		MaterialRules::MatchKind tracedKind = MaterialRules::MatchKind::None;
		const std::string desc = overlay.DescribeMatch("textures\\weapons\\2handrifle\\huntingrifle.dds", sig, &tracedRule, &tracedKind);
		if (tracedKind != MaterialRules::MatchKind::MeshExact || desc.find("mesh rule") == std::string::npos) {
			printf("FAIL DescribeMatch mesh: kind=%d desc=%s\n", (int)tracedKind, desc.c_str());
			++failures;
		}
	}

	// Phase 1 modular Overrides tests: A -> Z precedence, partial class merge, keyword layer priority, default reset, UTF-8 BOM, source provenance.
	{
		MaterialRules::Table mod = table;
		std::string errs;
		int addedA = 0, addedZ = 0, addedU = 0;
		const MaterialRules::Rule origMetal = mod.Get(mod.FindClass("metal"));

		// A_pack.txt (with UTF-8 BOM on line 1!)
		const std::string aTxt =
			"\xEF\xBB\xBF"
			"class metal rough=0.40-0.60\n"
			"file textures\\weapons\\2handrifle\\huntingrifle.dds wood\n"
			"folder textures\\modpack\\alpha\\ clothing final\n"
			"keyword redwood wood\n"
			"mesh \"OverrideMesh:0\" textures\\clutter\\box01.dds wood\n";
		if (!mod.Append(aTxt, errs, "Overrides\\A_pack.txt", &addedA) || addedA != 5) {
			printf("FAIL A_pack Append: added=%d errs=%s\n", addedA, errs.c_str());
			++failures;
		}
		// Partial class merge preserved metal=origMetal.Metal, Strength, Reflections, Tint while updating RoughMin/Max!
		const MaterialRules::Rule afterA = mod.Get(mod.FindClass("metal"));
		if (afterA.Metal != origMetal.Metal || fabs(afterA.Strength - origMetal.Strength) > 1e-4f ||
		    fabs(afterA.RoughMin - 0.40f) > 1e-4f || fabs(afterA.RoughMax - 0.60f) > 1e-4f) {
			printf("FAIL partial class merge A: metal=%d/%d str=%.2f/%.2f rough=%.2f-%.2f\n",
				afterA.Metal, origMetal.Metal, afterA.Strength, origMetal.Strength, afterA.RoughMin, afterA.RoughMax);
			++failures;
		}
		Expect(mod, "textures\\weapons\\2handrifle\\huntingrifle.dds", "wood");
		Expect(mod, "textures\\modpack\\alpha\\piece.dds", "clothing");
		// Narrower keyword "redwood" in A_pack beats base's broader "wood"!
		Expect(mod, "textures\\clutter\\redwood_plank.dds", "wood");

		// Z_override.txt overrides A_pack.txt across class, file, folder, keyword, and mesh, plus resets a base file to default!
		const std::string zTxt =
			"class metal rough=0.12-0.24\n"
			"file textures\\weapons\\2handrifle\\huntingrifle.dds chrome\n"
			"file textures\\architecture\\strip\\stripchrome01.dds default\n"
			"folder textures\\modpack\\alpha\\ chrome final\n"
			"keyword redwood polishedwood\n"
			"mesh \"OverrideMesh:0\" textures\\clutter\\box01.dds chrome\n";
		if (!mod.Append(zTxt, errs, "Overrides\\Z_override.txt", &addedZ) || addedZ != 6) {
			printf("FAIL Z_override Append: added=%d errs=%s\n", addedZ, errs.c_str());
			++failures;
		}
		const MaterialRules::Rule afterZ = mod.Get(mod.FindClass("metal"));
		if (afterZ.Metal != origMetal.Metal || fabs(afterZ.RoughMin - 0.12f) > 1e-4f || fabs(afterZ.RoughMax - 0.24f) > 1e-4f) {
			printf("FAIL partial class merge Z: metal=%d rough=%.2f-%.2f\n", afterZ.Metal, afterZ.RoughMin, afterZ.RoughMax);
			++failures;
		}
		Expect(mod, "textures\\weapons\\2handrifle\\huntingrifle.dds", "chrome");
		Expect(mod, "textures\\architecture\\strip\\stripchrome01.dds", "default");
		Expect(mod, "textures\\modpack\\alpha\\piece.dds", "chrome");
		Expect(mod, "textures\\clutter\\redwood_plank.dds", "polishedwood");
		MaterialRules::MeshSignals sig;
		sig.MeshName = "OverrideMesh:0";
		ExpectResolved(mod, "textures\\clutter\\box01.dds", sig, "chrome", "z-overrides-a-mesh");

		// Provenance check: DescribeMatch names Overrides\Z_override.txt
		const std::string zDesc = mod.DescribeMatch("textures\\clutter\\box01.dds", sig);
		if (zDesc.find("Overrides\\Z_override.txt") == std::string::npos) {
			printf("FAIL provenance Z mesh: got '%s'\n", zDesc.c_str());
			++failures;
		}
		MaterialRules::MeshSignals plainSig;
		const std::string kwDesc = mod.DescribeMatch("textures\\clutter\\redwood_plank.dds", plainSig);
		if (kwDesc.find("Overrides\\Z_override.txt") == std::string::npos) {
			printf("FAIL provenance Z keyword: got '%s'\n", kwDesc.c_str());
			++failures;
		}

		// VegasShaders.materials.user.txt (highest layer) beats Z_override.txt!
		const std::string uTxt =
			"file textures\\weapons\\2handrifle\\huntingrifle.dds glass\n"
			"mesh \"OverrideMesh:0\" textures\\clutter\\box01.dds metal\n";
		if (!mod.Append(uTxt, errs, "VegasShaders.materials.user.txt", &addedU) || addedU != 2) {
			printf("FAIL user.txt Append: added=%d errs=%s\n", addedU, errs.c_str());
			++failures;
		}
		Expect(mod, "textures\\weapons\\2handrifle\\huntingrifle.dds", "glass");
		ExpectResolved(mod, "textures\\clutter\\box01.dds", sig, "metal", "user-beats-z-mesh");
		const std::string uDesc = mod.DescribeMatch("textures\\clutter\\box01.dds", sig);
		if (uDesc.find("VegasShaders.materials.user.txt") == std::string::npos || uDesc.find("Overrides\\Z_override.txt") == std::string::npos) {
			printf("FAIL provenance user+class: got '%s'\n", uDesc.c_str());
			++failures;
		}
	}

	if (argc >= 3) {
		std::ifstream list(argv[2]);
		std::map<std::string, std::vector<std::string>> byClass;
		std::string line;
		size_t total = 0;
		while (std::getline(list, line)) {
			if (!line.empty() && line.back() == '\r') line.pop_back();
			const std::string p = MaterialRules::Normalize(line.c_str());
			if (!IsColourTexture(p)) continue;
			++total;
			byClass[table.Get(table.Match(p)).Name].push_back(p);
		}
		printf("%zu colour textures\n", total);
		for (auto& c : byClass) printf("  %-14s %6zu\n", c.first.c_str(), c.second.size());
		for (auto& c : byClass) {
			if (c.first == "default") continue;
			printf("\n[%s]\n", c.first.c_str());
			const size_t n = c.second.size(), shown = n < 20 ? n : 20;
			for (size_t i = 0; i < shown; ++i) printf("  %s\n", c.second[i * n / shown].c_str());
		}
	}
	printf(failures ? "\n%d FAILED\n" : "\nALL PASS\n", failures);
	return failures ? 1 : 0;
}
