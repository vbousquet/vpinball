# New renderer

**Status:** step 2 implemented on the `new-renderer` branch.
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

## Step 2 — Thin-surface translucency

### Scope

Port the direct-light portion of the depth-prepass translucency prototype:

- Thin-surface transmission for PBR materials lit from behind.
- No new serialized material field: the existing legacy wrap-lighting value is reinterpreted as the PBR transmission factor.
- ORM texture alpha as the per-texel transmission mask.
- Plastic material curation in the stock, test, and documentation tables.
- No colored translucent shadows in this step, since they require the shadow-map infrastructure that remains out of scope.

### Implemented

- **Renderer**
  - `pbrMapFlags.z` carries the saturated material transmission factor; the shader multiplies it by the ORM alpha mask (defaulting to 1 when no ORM map is bound).
  - Direct lighting accepts lights behind transmissive or see-through surfaces. Opaque non-transmissive surfaces remain gated by their geometric normal, avoiding normal-map light leaking at the terminator.
  - Backlit surfaces receive an ink-aware wrapped transmission lobe: light ink scatters wider than dark ink, and the transmitted light is filtered by the surface color.
  - Transmissive plastics also receive a roughness-dependent view transmission cone. The cone is evaluated against the outgoing view vector, so it peaks when looking through the sheet toward the light and widens as roughness increases.
  - Backlit transmission does not generate a specular lobe.
  - Transparent PBR parts add direct specular at full strength instead of multiplying it by alpha coverage, matching the existing environment-specular behavior.

- **Authoring**
  - The live editor presents the PBR wrap-lighting field as **Transmission** and documents the ORM alpha mask behavior.
  - The Win32 material dialog keeps the field editable for PBR materials and labels it as transmission, while legacy materials keep the wrap-lighting label and explanation.
  - No file-format version or serialization change was needed: the existing `WLIG`/`wrap_lighting` field round-trips unchanged.

- **Updated assets**
  - Stock folder packs: `blankTable.vpz`, `strippedTable.vpz`, `exampleTable.vpz`, and `lightSeqTable.vpz`.
  - Test assets: `test000-default-table.vpx` and `display-calibration.vpz`.
  - Documentation table: `docs/Nudge Test and Calibration.vpx` (`docs/Screen Size Calibration.vpx` was inspected and has no plastic materials to update).
  - Printed plastics use a transmission factor of 0.25; the clear `Opacity80` plastic uses 0.35. Existing authored plastic transmission values of 0.25/0.35 were preserved. Plastic materials that conversion had incorrectly made metallic (`Plastic Cobalt Blue`, `Opacity80`) are now dielectric so diffuse transmission is not suppressed.

### Deliberately excluded for this step

- Colored translucent shadows and the transmittance caster pass, including bumper-cap and hit-target casting; these depend on the shadow-map implementation.
- Refraction-probe transmission, Beer-Lambert thickness absorption, authored diffusion blur, and clear-coat layering.
- Shadowing, SSR, depth prepass, and probe specular resolve remain excluded as in step 1.

### Verification

- Focused PBR conversion/translucency doctest run: **6/6 test cases passed**.
- `bash .devin/scripts/dev.sh build`: Debug_BGFX x64 application, plugins, and test binary build successfully.
- Non-interactive doctest run: **319/319 test cases passed**, 15 skipped. The report contains 12 intentional physics-defect assertion failures that the suite marks as expected failures; final status is `SUCCESS`.
- `bash .devin/scripts/dev.sh check`: all changed `.cpp`/`.h` files are clang-format clean, use CRLF endings, and respect the UI include boundary.

## Progress log

- 2026-12-22: renderer specification documents archived; `new-renderer` worktree created from `master`; implementation started.
- 2026-12-22: step 1 completed: data model, authoring UI, Forward+ direct PBR shading, conversion tool, stock/test/docs table conversion, build/test/format validation.
- 2026-12-22: step 2 completed: direct-light thin-surface transmission, transmission authoring, stock/test/docs plastic material curation, conversion regression coverage, build/test/format validation.
