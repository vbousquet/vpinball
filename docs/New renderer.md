# New renderer

**Status:** step 1 implemented on the `new-renderer` branch.
**Started:** 2026-12-22.

## Purpose

This document is the living implementation plan and progress log for the target renderer rewrite.

## Step 1 — Forward+ PBR direct shading and authoring

### Scope

Implement the clean portion of the depth-prepass PBR prototype:

- PBR material data model and serialization.
- Per-part normal/ORM/emission texture authoring.
- BGFX forward PBR shading with clustered direct lighting.
- PBR light authoring.
- Whole-table conversion authoring tool.
- Conversion of the stock, test, and documentation tables.
- No shadow mapping, virtual shadowing, screen-space reflections, depth prepass, planar-probe specular resolve, or translucency in this step.

### Implemented

- **Data model and file formats**
  - `Material::PBR` with metallic, occlusion, emission color, and emission intensity.
  - Per-part normal, ORM, and emission texture slots on the 13 PBR-capable part types: bumper, decal, flipper, gate, hit target, kicker, plunger, primitive, ramp, rubber, spinner, surface, and trigger.
  - `LightType::{Classic, Halo, PBR}` replacing the legacy bulb boolean as the authoritative serialized light render type. Legacy `Bulb` script writes still map to Classic/Halo for compatibility and therefore intentionally un-convert a PBR light; the conversion tool warns when table script text appears to do this.
  - File format version 1091. Fields round-trip through both BIFF `.vpx` and JSON `.vpz` serialization.

- **Authoring**
  - Live-editor and Win32 material surfaces expose the PBR factors when a PBR material is edited.
  - Live-editor and Win32 part visual panes expose normal/ORM/emission map selectors.
  - PBR lights have a point-light editor overlay and translation-only transform editing.
  - The live editor has a **Tools → Convert to PBR...** modal with preview, selective conversion, undo support, roughness remapping, optional metallic derivation, insert-light exclusion, intensity scaling, and `.Bulb` script-reference warnings.

- **Renderer**
  - BGFX-only PBR path, enabled by `Player_PBR` and requiring compute-capable hardware.
  - PBR materials use dedicated textured/untextured, opaque/alpha-tested/transparent shader variants.
  - Shading includes base color, tangent-space normal maps, packed ORM factors, emission, environment diffuse irradiance, environment specular through the split-sum approximation, and GGX direct lighting.
  - Transparent PBR parts use premultiplied output and `ONE/INVSRC_ALPHA` blending.
  - PBR materials are always rendered dynamically because their lighting state cannot be frozen in the static prepass.
  - PBR lights do not draw a legacy insert/halo surface; they feed the Forward+ light list.
  - The Forward+ list is CPU-packed per frame into a 256×32 RGBA32F texture: up to 256 lights over an adaptive world-space XY grid of up to 32×16 cells and 16 lights per cell. Light color, animated intensity, fading state, incandescent tint, height, and falloff are evaluated per frame.
  - Direct attenuation is windowed inverse-square with a smooth cutoff at the authored falloff range.

- **Converted assets**
  - Stock folder packs: `blankTable.vpz`, `strippedTable.vpz`, `exampleTable.vpz`, and `lightSeqTable.vpz`.
  - Test assets: `test000-default-table.vpx` and `display-calibration.vpz`.
  - Documentation tables: `docs/Nudge Test and Calibration.vpx` and `docs/Screen Size Calibration.vpx`.
  - Visual materials were converted to PBR; physics-only materials intentionally remain legacy. Halo scene/GI lights were converted to PBR. Insert and pass-through Classic lights remain Classic so their artwork is preserved.

### Deliberately excluded for this step

The following depth-prepass prototype pieces were not ported:

- PBR shadow modes and shadow/cube/virtual shadow-map infrastructure.
- SSR, the specular sideband attachments, the specular resolve pass, planar-probe specular blending, and probe influence ranges.
- The depth prepass and its motion/normal material sideband data.
- Translucency, clear-coat layering, and the later direct-light quality refinements.
- An `ILight.PBR` script property.

### Verification

- `bash .devin/scripts/dev.sh build`: Debug_BGFX x64 application, plugins, and test binary build successfully.
- Non-interactive doctest run: **317/317 test cases passed**, 15 skipped. The report contains 12 intentional physics-defect assertion failures that the suite marks as expected failures; final status is `SUCCESS`.
- `bash .devin/scripts/dev.sh check`: all changed `.cpp`/`.h` files are clang-format clean, use CRLF endings, and respect the UI include boundary.
- Serialization coverage includes `.vpx` and `.vpz` round-trips for the new material, light, and per-part texture fields.
- `tests/parts/test-pbr-conversion.cpp` verifies the conversion heuristics and that the converted stock test table has no remaining convertible visual legacy materials or Halo lights.

### Progress log

- 2026-12-22: renderer specification documents archived; `new-renderer` worktree created from `master`; implementation started.
- 2026-12-22: step 1 completed: data model, authoring UI, Forward+ direct PBR shading, conversion tool, stock/test/docs table conversion, build/test/format validation.
