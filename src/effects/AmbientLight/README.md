# AmbientLight (Unified Indirect Lighting: AO + Skylighting + GI)

Pure-Vulkan (`VulkanOnly() == true`, zero `ID3DXEffect` / zero D3D9 fallback) indirect lighting effect replacing the legacy `AmbientOcclusion`, `BounceLight`, and D3D9 `AmbientLight` pipelines.

## Architecture
- **Core passes (`AmbientLight.cpp`):** Direct std140 UBO (`ALExtConstants`, 1 upload/frame) driving `Prepare` -> `SmoothPass` -> `Estimate` (`GTAO + Bent Normals` MRT1 / `SSGI Visibility Bitmask` / `RT Estimate`) -> `BlurPass` (with inline G-buffer grass mask) -> `Accumulate` / `GIAccumulate` (temporal AO + oct-encoded bent normals in `occlusionHistory.ba` + GI history) -> indoor `Stats`/`Reduce` -> `Apply` (`MultiBounceAO`, bent-normal sky bias & LightGrid lookup, Hybrid `SSGI + LightGrid` energy conservation, inline G-buffer metal-split, folded `SunShadowApply`, reactive 1st-person viewmodel lighting).
- **Skylighting & RT (`AmbientLightSkyRt.cpp`):** Pure-Vulkan `AmbientOcclusionSky.spv` (HeightMap ortho sky visibility) and `AmbientOcclusionSkyRT.spv` + `NvrRtHelper` (`RtAOTrace` / `RtGITrace` / `RtRadianceCache`) hosted directly on `AmbientLightEffect`.

## Settings (~23 keys)
- `Status.Enabled`: master switch.
- `Main`: `AOMode` (0 Off / 1 Raster GTAO+MB+Bent / 2 RT AO), `SkyMode` (0 Off / 1 HeightMap / 2 RT Sky), `GIMode` (0 Off / 1 SSGI / 2 LightGrid / 3 Hybrid / 4 RT GI), `Quality` (0..2), `RTMultiBounce`.
- `AO`: `Strength`, `Radius`, `Darkest`, `DrawDistance`, `NormalSmoothing`, `MultiBounce`.
- `Sky`: `Strength`, `Distance`, `DarkenReflections`.
- `GI`: `StrengthExterior`, `StrengthNight`, `StrengthInterior`, `Distance`, `AmbientReplaceExterior`, `AmbientReplaceInterior`, `AmbientFloor`, `GlowStrength`.
- `Debug`: `DebugView` (Internal).
