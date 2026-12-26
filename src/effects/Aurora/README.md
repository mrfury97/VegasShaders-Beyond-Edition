# Aurora Borealis (`src/effects/Aurora/`)

Multi-layer 3D volumetric northern lights for Fallout: New Vegas night skies.

## Rendering Path
- **Deferred-first pre-particles sky pass:** Half-res (`W/2 x H/2` `A16B16G16R16F`) volumetric curved-shell curtain raymarch (`Compute/AuroraMarch.spv`, D3D9 fallback `Effects/Aurora.fx.hlsl` `March`) into `TESR_AuroraBuffer`, then hardware far-plane depth-tested linear HDR composite (`WorldSky` technique) in `RenderBlendedHook` right **before** `VolumetricClouds::CompositeIntoWorldSky`.
- **Why this order:**
  - Mountains, buildings, trees, and terrain LOD occlude curtains cleanly via hardware Z-test.
  - Stars and moon shine through unimpeded via additive linear HDR emission.
  - `VolumetricClouds` runs immediately afterward, naturally silhouetting dark clouds in front of the aurora.
  - Snow particles, smoke, glass, volumetric fog, reflections (`ReflectionsSkyPano`), bloom, exposure, and DLSS/TAA all layer cleanly in front.
- **Fallback:** `EffectChain::PreStep_Aurora` runs before `PreStep_VolumetricClouds` when `WorldSky` did not draw.
- **Water reflections & sky ambient:** Draws additively into FNV's planar water reflection pass (right before `VolumetricClouds` clouds in the reflection so clouds silhouette in water too), and contributes an optional subtle night ambient tint to `PBRShaders::IblAmbient`.
- **Zero daytime/interior cost:** Early-outs on CPU (`0.00 ms`) indoors or whenever `effectiveIntensity <= 0.001`.
