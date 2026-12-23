#!/usr/bin/env bash
# compile-compute.sh [name ...]  (UNOFFICIAL 2026-10-26, updated 2026-12-05):
# Compiles the Vulkan pass shaders in src/hlsl/NewVegas/Compute as SPIR-V:
#   - <stem>.{frag,comp} -> <stem>.spv (generic passes)
#   - Gpu* .vert/.frag stage-named passes -> <file>.spv (e.g. GpuReflCube.vert.spv, GpuReflCubeOpaque.frag.spv)
#   - Rt/*.comp + RT_VARIANTS -> Rt/<out>.spv (Vulkan 1.2)
#   - CUSTOM_VARIANTS -> multi-pass / renamed .spv outputs (GpuWorldCull*, GpuWorldHiz*, GpuGrass*, GpuParticles*, DepthOfFieldPbrScatter*)
#   - variants.txt -> <frag>-<suffix>.spv (spirv-opt -O + spirv-val)
# Needs glslangValidator, spirv-opt and spirv-val on PATH. Names given: only those matching outputs/sources.
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/../../src/hlsl/NewVegas/Compute"
want() { [ ${#NAMES[@]} -eq 0 ] && return 0; local n; for n in "${NAMES[@]}"; do [ "$n" = "$1" ] && return 0; done; return 1; }
NAMES=("$@")
n=0

# 1. Generic single-output *.frag / *.comp -> <stem>.spv
for f in *.frag *.comp; do
  [ -e "$f" ] || continue
  b="${f%.*}"
  case "$f" in
    GpuWorld.frag|GpuWorldCoat.frag|GpuWorldPayload.frag|GpuWorldBlend.frag|GpuWorldMotion.frag|GpuShadowOpaque.frag|GpuShadowAlpha.frag|GpuCubeShadowOpaque.frag|GpuCubeShadowAlpha.frag|GpuReflCubeOpaque.frag|GpuReflCubeAlpha.frag|GpuGrassCard.frag|GpuGrassCardShadow.frag|GpuLeaf.frag|GpuWorldCull.comp|GpuWorldHizBuild.comp|DepthOfFieldPbrScatterFS.frag)
      continue ;;
  esac
  want "$b" || continue
  env=vulkan1.1
  if grep -qE "GL_EXT_ray_query|GL_EXT_nonuniform_qualifier" "$f"; then env=vulkan1.2; fi
  if ! log=$(glslangValidator -V --target-env $env -o "$b.spv" "$f" 2>&1); then echo "$log" >&2; echo "FAILED: $f" >&2; exit 1; fi
  spirv-val --target-env $env "$b.spv"
  n=$((n+1))
done

# 2. Bindless GpuDrivenWorld / GpuGrassCard / GpuLeaf stage-named .vert/.frag -> <file>.spv (Vulkan 1.2)
for f in GpuWorld.vert GpuWorld.frag GpuWorldCoat.frag GpuWorldPayload.frag GpuWorldBlend.vert GpuWorldBlend.frag GpuWorldMotion.vert GpuWorldMotion.frag GpuShadow.vert GpuShadowRing0.vert GpuShadowOpaque.frag GpuShadowAlpha.frag \
         GpuCubeShadow.vert GpuCubeShadowOpaque.frag GpuCubeShadowAlpha.frag \
         GpuReflCube.vert GpuReflCubeOpaque.frag GpuReflCubeAlpha.frag \
         GpuGrassCard.vert GpuGrassCard.frag GpuGrassCardShadow.vert GpuGrassCardShadow.frag \
         GpuLeaf.vert GpuLeaf.frag; do
  [ -e "$f" ] || continue
  b="${f%.*}"
  want "$f" || want "$b" || continue
  if ! log=$(glslangValidator -V --target-env vulkan1.2 -o "$f.spv" "$f" 2>&1); then echo "$log" >&2; echo "FAILED: $f" >&2; exit 1; fi
  spirv-val --target-env vulkan1.2 "$f.spv"
  n=$((n+1))
done

# 3. Renamed / multi-pass outputs loaded explicitly by C++
while read -r out src env defs; do
  [ -n "$out" ] || continue
  b="${src%.*}"
  want "$out" || want "${out%.*}" || want "$src" || want "$b" || continue
  # shellcheck disable=SC2086
  if ! log=$(glslangValidator -V --target-env "$env" $defs -o "$out.spv" "$src" 2>&1); then echo "$log" >&2; echo "FAILED: $out ($src)" >&2; exit 1; fi
  spirv-val --target-env "$env" "$out.spv"
  n=$((n+1))
done <<'CUSTOM_VARIANTS'
GpuWorldCullPass1        GpuWorldCull.comp           vulkan1.2
GpuWorldCullPass2        GpuWorldCull.comp           vulkan1.2 -DPASS2
GpuWorldOpaque.frag      GpuWorld.frag               vulkan1.2 -DGPU_WORLD_OPAQUE
GpuWorldCoatPayload.frag GpuWorldPayload.frag        vulkan1.2 -DGW_PAYLOAD_COAT
GpuWorldOuter.vert       GpuWorld.vert               vulkan1.2 -DOUTER_COMPACT_VERT
GpuShadowOuter.vert      GpuShadow.vert              vulkan1.2 -DOUTER_COMPACT_VERT
GpuReflCubeOuter.vert    GpuReflCube.vert            vulkan1.2 -DOUTER_COMPACT_VERT
GpuWorldHizBase          GpuWorldHizBuild.comp       vulkan1.1
GpuWorldHizMip           GpuWorldHizBuild.comp       vulkan1.1 -DMIP_PASS
GpuGrassNearVS           GpuGrass.vert               vulkan1.1 -DGG_FAR=0
GpuGrassFarVS            GpuGrass.vert               vulkan1.1 -DGG_FAR=1
GpuGrassNearCasterVS     GpuGrass.vert               vulkan1.1 -DGG_CASTER=1 -DGG_FAR=0
GpuGrassFarCasterVS      GpuGrass.vert               vulkan1.1 -DGG_CASTER=1 -DGG_FAR=1
GpuGrassNearRecordsVS    GpuGrass.vert               vulkan1.1 -DGG_RECORDS=1 -DGG_FAR=0
GpuGrassFarRecordsVS     GpuGrass.vert               vulkan1.1 -DGG_RECORDS=1 -DGG_FAR=1
GpuGrassCount            GpuGrassCull.comp           vulkan1.1 -DGG_COUNT=1
GpuParticlesVS           GpuParticles.vert           vulkan1.1
GpuParticlesFS           GpuParticles.frag           vulkan1.1
DepthOfFieldPbrScatterVS DepthOfFieldPbrScatter.vert vulkan1.1
DepthOfFieldPbrScatterFS DepthOfFieldPbrScatterFS.frag vulkan1.1
CUSTOM_VARIANTS

# 4. RT helper's passes (NvrRtHelper.exe, 64-bit; Vulkan 1.2)
for f in Rt/*.comp; do
  [ -e "$f" ] || continue
  b="${f%.*}"
  want "$(basename "$b")" || continue
  if ! log=$(glslangValidator -V --target-env vulkan1.2 -o "$b.spv" "$f" 2>&1); then echo "$log" >&2; echo "FAILED: $f" >&2; exit 1; fi
  spirv-val --target-env vulkan1.2 "$b.spv"
  n=$((n+1))
done

while read -r out src defs; do
  want "$out" || want "$src" || continue
  # shellcheck disable=SC2086
  if ! log=$(glslangValidator -V --target-env vulkan1.2 $defs -o "Rt/$out.spv" "Rt/$src.comp" 2>&1); then echo "$log" >&2; echo "FAILED: Rt/$out" >&2; exit 1; fi
  spirv-val --target-env vulkan1.2 "Rt/$out.spv"
  n=$((n+1))
done <<'RT_VARIANTS'
RtGITrace RtAOTrace -DRT_GI_PASS
RtRadianceCache RtAOTrace -DRT_CACHE_PASS
RtLampTraceSplit RtLampTrace -DSPLIT
RtLampTraceExterior RtLampTrace -DEXTERIOR
RtLampTraceSigma RtLampTrace -DSIGMA
RtPathTraceGrid RtPathTrace -DPT_LIGHT_GRID
RtPathTraceGI RtPathTrace -DPT_RESTIR_GI
RtPathTracePrimary RtPathTrace -DPT_SPLIT_PRIMARY
RtPathTracePrimaryGrid RtPathTrace -DPT_SPLIT_PRIMARY -DPT_LIGHT_GRID
RtPathTraceSpatial RtPathTrace -DPT_SPLIT_SPATIAL
RtPathTraceBounce RtPathTrace -DPT_SPLIT_BOUNCE
RtPathTraceBounceGrid RtPathTrace -DPT_SPLIT_BOUNCE -DPT_LIGHT_GRID
RtShadowDenoiseTemporalSun RtShadowDenoiseTemporal -DSUN
RtShadowDenoiseTemporalLamps RtShadowDenoiseTemporal -DLAMPS
RtShadowDenoisePostBlur RtShadowDenoiseBlur -DPOST
RtShadowDenoisePackSun RtShadowDenoisePack -DSUN
RtShadowDenoisePackLamps RtShadowDenoisePack -DLAMPS
RT_VARIANTS

# 5. variants.txt -> <frag>-<suffix>.spv (spirv-opt -O + spirv-val)
v=0
while read -r frag suffix defs; do
  case "$frag" in ""|\#*) continue ;; esac
  want "$frag" || want "$frag-$suffix" || continue
  out="$frag-$suffix.spv"
  src="$frag.frag"; [ -e "$src" ] || src="$frag.comp"
  env=vulkan1.1
  if grep -qE "GL_EXT_ray_query|GL_EXT_nonuniform_qualifier" "$src"; then env=vulkan1.2; fi
  # shellcheck disable=SC2086
  if ! log=$(glslangValidator -V --target-env $env $defs -o "$out.tmp" "$src" 2>&1); then echo "$log" >&2; echo "FAILED: $frag $suffix" >&2; exit 1; fi
  spirv-opt -O --target-env=$env "$out.tmp" -o "$out"
  rm -f "$out.tmp"
  spirv-val --target-env $env "$out"
  v=$((v+1))
done < <(tr -d '\r' < variants.txt)

echo "compiled $n shaders, $v variants"
if command -v py >/dev/null 2>&1 && py -3.10 -I -c "" >/dev/null 2>&1; then
  py -3.10 -I ../../../../tools/nvr-dxvk/refl-hashes.py
else
  py=""
  for c in python python3; do command -v "$c" >/dev/null 2>&1 && "$c" -c "" >/dev/null 2>&1 && { py="$c"; break; }; done
  if [ -n "$py" ]; then "$py" -I ../../../../tools/nvr-dxvk/refl-hashes.py
  else echo "NOTE: no python: run tools/nvr-dxvk/refl-hashes.py by hand (Reflections.cpp's shader-file hashes)" >&2; fi
fi
