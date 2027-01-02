# New renderer

**Status:** steps 1 to 10 implemented on the `new-renderer` branch (rebased on master); steps 11+ planned in the roadmap below. Interactive visual review of steps 7, 9 and 10 remains pending.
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
  - Shading includes base color, tangent-space normal maps, packed ORM factors, emission, environment diffuse irradiance, environment specular through the split-sum approximation, and half-vector GGX direct lighting.
  - Specular anti-aliasing widens the GGX lobe by the normal variance integrated over the pixel footprint (Toksvig-style, in alpha space): the shortening of the filtered normal map sample measures the texture normal distribution whatever the texel/pixel ratio, and screen-space derivatives of the shading normal add geometric curvature and unaveraged detail. Without it, high-frequency normal maps on smooth metals alias into per-pixel white glitter instead of reading as a broad sheen.
  - Transparent PBR parts use premultiplied output and `ONE/INVSRC_ALPHA` blending.
  - PBR materials are always rendered dynamically because their lighting state cannot be frozen in the static prepass.
  - PBR lights do not draw a legacy insert/halo surface; they feed the Forward+ light list.
  - The Forward+ list is CPU-packed per frame into a 256×64 RGBA32F texture: up to 256 lights over an adaptive world-space XY grid of up to 32×32 cells and 16 lights per cell. Each light uses three texels carrying position/range, radiance/bake index, and spherical emitter radius. Light color, animated intensity, fading state, incandescent tint, height, falloff, and emitter radius are evaluated per frame.
  - Direct attenuation is windowed inverse-square with a smooth cutoff at the authored falloff range. Direct specular treats PBR lights as spherical emitters using Karis/UE-style representative-point evaluation and spherical-area energy normalization rather than collapsing them to point highlights; diffuse transmission/absorption keeps the center-light approximation.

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

## Step 3 — Baked static environment occlusion and bent normals

### Scope

Port the bake-ao prototype's static environment occlusion engine into the Forward+ PBR renderer:

- Static geometry extraction, BVH construction, xatlas receiver UV generation, conservative receiver rasterization, occlusion/bent-normal baking, denoising, and dilation.
- CPU reference engine and BGFX GPU compute engine with CPU fallback.
- Direct bake-atlas sampling through a second render-mesh UV channel, replacing the prototype's obsolete screen-space bake-data prepass.
- Integration with both legacy basic shading and the new PBR shading path.
- Author-time inspection and diagnostics in the live editor.
- No baked direct-light shadowing, colored lighting, or persistent bake cache in this step.

### Implemented

- **Bake scene and runtime**
  - Static rest-pose geometry is extracted into an immutable playfield-space snapshot. Covered part types are static primitives (including the special playfield mesh), rubbers, ramps, non-droppable surfaces, bumper bases/caps, gate and spinner brackets, and light bulb sockets/shells.
  - Opaque supported geometry is both an occlusion receiver and an occluder. Transparent geometry can attenuate visibility as an occluder but is not a receiver in v1. Texture alpha, alpha-test thresholds, material opacity, and primitive opacity are taken into account by shadow rays.
  - Bake execution is asynchronous and debounced behind static-scene edits: extraction and xatlas preparation happen off the render-critical path, baking progresses in chunks, and final bake-aware mesh copies are published only when the denoised atlas is complete. For play sessions, the initial bake is instead driven to completion during startup (see step 4); later rebuilds remain asynchronous.
  - The CPU reference engine uses a progressive low-discrepancy cosine-hemisphere sequence (64 visibility rays per receiver texel) on a small worker pool.
  - The BGFX GPU engine packs the BVH, triangles, receiver texels, material attributes, and occluder alpha atlas into compute-readable data, dispatches sample chunks over multiple frames, finalizes on GPU, reads back asynchronously, and shares the same CPU denoising/dilation postprocess. Unsupported or failed GPU execution falls back to the CPU engine.
  - `Player_BakeAOEngine` selects Automatic/CPU/GPU for diagnostics; Automatic prefers GPU when the active backend supports the required compute/image-write features.

- **Atlas and render integration**
  - Receiver UVs are generated with xatlas, capped at 2048 pixels, conservatively rasterized, edge-aware denoised, and dilated.
  - Bake-aware copies of receiver render meshes carry their original position/normal/base UV in the first UV channel and the atlas UV in a new second UV channel. They are substituted per part/submesh only after the final bake is published, keeping the visual mesh path otherwise unchanged.
  - The atlas stores the visibility in alpha and the encoded bent normal in RGB. Invalid texels are filled before use, so receivers can sample it directly without a screen-space lookup or prepass.
  - Legacy basic shading multiplies baked visibility into environment diffuse/glossy/specular contributions and redirects the diffuse irradiance lookup along the bent normal.
  - PBR shading multiplies baked visibility into the ORM occlusion used by indirect diffuse/specular shading and redirects the diffuse irradiance lookup along the bent normal. Direct punctual lighting is intentionally unaffected: this is environment occlusion, not baked shadowing.
  - Baked shading is view-independent and therefore works both through the accumulated static prepass and direct dynamic rendering (including VR). PBR receivers remain dynamic as before.
  - Bent normals are transformed from playfield space back into each part reference space for environment lookup.

- **Authoring and inspection**
  - The Ambient Occlusion graphics setting has a BGFX-only **Baked** mode. The mode is encoded through the legacy DisableAO/DynamicAO boolean pair to avoid a settings migration.
  - The renderer inspection dialog exposes bake UV, AO, and bent-normal overlays, progress/statistics, atlas previews, the compute engine result, and a manual rebuild action.

### Deliberately excluded for this step

- Baked direct-light shadows, colored lighting, irradiance volumes, reflections, and persistent/cached bake data.
- Occlusion receivers for transparent parts and currently unsupported dynamic or specialized part types.
- Shadow mapping, SSR, depth prepass, and probe specular resolve remain excluded as in the previous steps.

### Verification

- `tests/misc/test-bake-environment.cpp` covers AO mode encoding, the visibility kernel, translucent/alpha-tested coverage, UV generation, conservative rasterization, edge occlusion, bent-normal encoding, self-occlusion avoidance, scene extraction, surface duplication rules, and GPU scene packing.
- `tests/render/test-bake-gpu.cpp` covers GPU compute smoke execution and compares the GPU result against the CPU reference on the default test table.
- Debug_BGFX x64 application and test binaries build successfully after the final integration cleanup.
- Non-interactive doctest run: **329/329 test cases passed**, 17 skipped. The report contains 12 intentional physics-defect assertion failures that the suite marks as expected failures; final status is `SUCCESS`.
- Render doctest run for the bake GPU tests: **2/2 test cases passed**. CPU/GPU render comparison: mean absolute difference 0.731601, large-difference ratio 4.17953e-06.

## Step 4 — Baked direct-light occlusion

### Scope

Add baked shadowing for static PBR direct lights on opaque bake receivers:

- Per-texel selection of the strongest influencing PBR lights, with lower-ranked candidates backfilling slots left unused by fully unoccluded lights.
- Penumbra-integrated visibility over the authored spherical emitter radius.
- Spectral transmission through tinted transparent plastic and alpha-tested occluders, extending the environment-bake transmission walk.
- Runtime modulation of the analytic diffuse, transmitted, and glossy direct-light terms before evaluation of each light.
- Validation of the visibility kernel, slot truncation, penumbra integration, extraction, and slot-data postprocessing.
- No indirect transport, shadow maps, or bake caching in this step.

### Implemented

- **Bake scene and kernel**
  - Static PBR lights are extracted into the immutable bake scene with owner keying, playfield-space position, color, full-on intensity, falloff, and emitter radius. Up to 255 lights can be represented because the runtime slot index texture stores light index + 1 in bytes and zero means empty.
  - Each receiver texel ranks influencing lights by their runtime windowed inverse-square footprint, color luminance, intensity, and receiver-side cosine. Both receiver sides are considered so thin-surface transmission can consume back-side lights; opaque receivers still gate them analytically at shading time.
  - Candidate visibility is integrated in descending contribution order. A candidate whose quantized spectral visibility is white is not written because the missing-slot runtime fallback is already white; lower-ranked candidates are evaluated instead until four occluded lights are slotted or the ray budget is exhausted. Evaluation is bounded to the original worst-case budget of 64 visibility rays per texel (four fully integrated spherical emitters), so this backfill improves slot use without raising the previous maximum ray count. Lights outside the slot or ray budgets remain on the existing Forward+ path but are unshadowed; texels with positive contributors left unevaluated are counted as truncated in the bake diagnostics.
  - Emitter visibility is integrated with a deterministic bit-reversed Fibonacci-sphere sequence (16 samples, with an adaptive early-out after 8 fully converged samples). Point lights cost a single ray.
  - Shadow rays use a spectral multi-crossing transmission kernel derived from the environment-occlusion walk. Texture/material alpha remains coverage rather than transmittance. At each crossing, uncovered texels transmit white, while covered texels transmit the material's shading-space base color multiplied by its bilinearly sampled base-color texture, thin-surface transmission factor, and ORM-alpha transmission mask. Crossings multiply spectrally, so stacked tinted plastics compose correctly. Back-side rays may cross the receiver itself without self-shadowing.
  - Slot visibility is slot-aware denoised (RGB channels are only mixed when neighboring texels assign their slots to the same light) and dilated as one coherent index/visibility record.

- **GPU direct-light execution**
  - The BGFX compute engine now executes both environment occlusion and direct-light visibility. The shared `bake_ray.sh` kernel ports closest-hit BVH traversal, UV/shading-normal reconstruction, bilinear occluder-texture sampling, scalar environment transmission, and spectral direct-light transmission to compute shaders.
  - The GPU direct-light pass reproduces the CPU per-texel candidate scan, descending-contribution selection, ascending-index tie break, quantized-white elision, slot backfill, spherical-emitter integration, adaptive early-out, and 64-ray worst-case budget. Exact emitter rotations are decorrelated rather than bitwise identical because the GPU kernel uses 32-bit hashes; the CPU engine remains the reference oracle.
  - Occluder base-color/alpha and ORM transmission textures are packed as linear RGBA into one compute atlas. Static lights are packed with position, emitter radius, falloff, and static selection weight `intensity * luminance(color)`; light color and intensity remain dynamic at runtime.
  - Direct-light rows are dispatched in small chunks. The pass writes the logical slot-index atlas, the 2x2-subtexel spectral visibility atlas, and compact per-texel ray/selection statistics. CPU worker threads then perform the same readback decode, slot-aware denoising, and coherent dilation as the CPU engine, so downstream shading and inspection consume one common layout.

- **Runtime and shading**
  - The bake publishes a logical RGBA8 atlas of per-texel light slot indices and a spectral visibility atlas whose RGBA texels carry RGB visibility in a 2×2 sub-texel footprint per logical receiver texel (one sub-texel per light slot). Since neighboring texels can assign their four slots independently, shading performs light-aware bilinear reconstruction: it gathers the 2×2 corner texels, matches the evaluated light independently in each texel, fetches that slot's spectral visibility, and interpolates only the matched visibilities. A missing slot keeps the truncation fallback of unshadowed light.
  - The Forward+ light record carries the bake light index + 1 in its previously unused alpha component. The PBR shader compares the clustered light against the four corner-texel slots and multiplies that light's radiance by the reconstructed spectral visibility before diffuse, thin-surface transmission, and GGX specular evaluation.
  - Light color, intensity, fading, flashing, and incandescent tint remain fully dynamic because the bake stores only occlusion.
  - Runtime light positions are now transformed into playfield space in the Forward+ list, matching the bake extraction for parts authored in nested reference spaces.
  - A light whose runtime position no longer matches its baked position is detached from the baked visibility lookup rather than applying a stale shadow. This is a safety net only; animated-position lights remain outside the baked-light model.
  - Direct-light visibility uses the same execution engine as environment occlusion: CPU workers for the CPU reference engine, BGFX compute for the GPU engine. If GPU resource creation or execution fails, the runtime restarts both kernels on the CPU reference engine.
  - In play sessions using baked ambient occlusion, the initial bake is the final startup preparation step. It runs after script initialization has established the table rest state and after the session has been suspended, but before the PREPARING screen closes or physics starts. The startup screen is opened even when texture preparation is skipped for an in-place live-copy switch. The startup loop keeps submitting loading frames so GPU bake dispatches and readbacks can progress, maps bake progress onto the loading progress bar, and falls back to the normal asynchronous in-game bake only if rendering stops producing frames (for example an unfocused OpenXR session) or startup is cancelled. Full-edit sessions do not run startup script/loading flow and keep the asynchronous bake.
  - Renderer inspection reports baked light count, covered texels, truncated texels, and direct-light ray count. It also exposes a per-light direct-light visibility overlay with a baked-light selector, a colorized slot-assignment overlay, and atlas previews. The visibility overlay uses the same light-aware filtered spectral reconstruction as shading and displays its actual tint, with dark blue marking texels that have no occlusion record for the selected light (outside its influence, fully unoccluded, or outside the bake budget).

### Deliberately excluded for this step

- Spectral or transmissive indirect environment transport. Environment occlusion keeps the existing scalar coverage-based transmission walk; only direct-light visibility is spectral.
- A shadow-map or clustered fallback for lights truncated beyond four slots, runtime-position-animated lights, transparent receivers, indirect transport, and persistent bake caching.

### Verification

- `tests/misc/test-bake-environment.cpp` covers open-light elision, lower-ranked occluded-light backfill, open/blocked/translucent point-light visibility, finite-emitter penumbra integration, four-slot ranking and overflow, back-side receiver self-shadow avoidance, spectral transmission through tinted plastic, alpha holes, ORM transmission masks, stacked-filter multiplication, direction symmetry, coherent slot-record postprocessing, and light-aware denoise matching.
- `tests/parts/test-light.cpp` covers PBR light extraction positions, color, intensity, falloff, and emitter radius.
- Focused direct-light doctest run: **3/3 test cases passed** (95 assertions).
- `bash .devin/scripts/dev.sh build`: Debug_BGFX x64 application, plugins, and test binary build successfully, including all PBR bake shader variants.
- Non-interactive doctest run: **333/333 test cases passed**, 20 skipped. The report contains 12 intentional physics-defect assertion failures that the suite marks as expected failures; final status is `SUCCESS`.
- Bake render doctest run: **5/5 test cases passed** (61 assertions). The end-to-end runs verify that both CPU and GPU startup bakes are already complete when gameplay frame 2 prepares, verify that an in-place base/live-copy switch also completes its bake before the first frame of the new session, reach bake completion with nonzero direct-light ray and covered-texel counts, extract the table's PBR lights, verify that runtime lights still match their baked positions and owner keys, validate the direct-light inspection overlay signature (blueRatio 0.383204, brightGrayRatio 0.0180411), and validate chromatic spectral visibility through raised table plastics (green-dominant chromatic ratio 0.00307581 against a 0.001 threshold). The captured render shows smooth localized direct-light shadows under the lane guides. CPU/GPU render comparison: mean absolute difference 0.642313, large-difference ratio 3.53652e-06.
- Cross-backend compute-shader generation for the bake group succeeds for Metal, ESSL, and WGSL in addition to the Windows DXBC/DXIL/GLSL/SPIR-V variants built by the MSVC project.
- `bash .devin/scripts/dev.sh check`: all changed `.cpp`/`.h` files are clang-format clean, use CRLF endings, and respect the UI include boundary.

## Roadmap — Godot audit evolution plan

This roadmap derives from the January 2027 audit of this renderer against the Godot 4.5 Forward+ clustered PBR shading. The audit concluded that the core metallic/roughness GGX baseline converges with Godot, that the pinball-specific lighting architecture (spherical bulbs, spectral baked visibility, analytic ball shadows, table-space clustering, split-sum-owned Hi-Z reflections, hybrid specular AA) is a strength to preserve, and that the principal gaps are, in priority order: environment prefilter physical consistency, BRDF energy/visibility coupling, texture color-space interoperability, material coverage (clearcoat, ball), dynamic shadow generality, and diffuse indirect transport. The steps below are ordered so that validation infrastructure lands before any shading change, and each shading change is verified against the harness of step 5.

## Step 5 — PBR conformance validation harness (implemented)

### Scope

Build the reference-validation infrastructure that all later shading steps are verified against:

- A conformance test table asset: roughness/metallic sphere matrix under controlled lighting, plus thin plastic transmission cases and finite-bulb radius/penumbra cases.
- Test-side shading isolation controls: direct-only, IBL-only, specular-only, diffuse-only evaluation modes, so each term can be validated independently of the others.
- White-furnace validation: a uniform environment must conserve energy (a white dielectric returns the environment unchanged at all roughnesses; metals return it tinted by albedo).
- An independent CPU reference integrator in the test suite (not shared with the shader implementation) evaluating the same microfacet model by numerical integration, so direct and indirect terms can be compared numerically rather than only visually.
- Image-comparison metrics reusing the render-doctest capture infrastructure of the bake tests, with quantitative thresholds per scenario.

### Deliberately excluded for this step

- No shading change: the harness characterizes the current implementation first, including known divergences (power-cosine prefilter, occluded-energy kd coupling, white F90).
- No Godot engine capture automation; the reference is the independent integrator, with Godot/Filament renders used only for visual cross-checking during development.

### Verification

- The harness runs in the non-interactive doctest suite with deterministic seeds.
- Baseline captures and numerical deviations of the current implementation are recorded in this document as the reference point for steps 6 and 7.

## Step 6 — GGX environment prefiltering (implemented)

### Scope

Replace the legacy power-cosine environment convolution with a perceptual-roughness-calibrated GGX prefilter, closing the largest correctness gap identified by the audit:

- Replace the resolution-dependent power-cosine lobe chain in `Renderer::EnvmapPrecalc` with GGX importance sampling of the half-vector distribution, with solid-angle/PDF-aware source mip selection, following the structure of the Godot `cubemap_roughness.glsl` compute kernel while keeping the equirectangular layout.
- Define and calibrate the perceptual-roughness-to-mip mapping against the generated lobe widths instead of the current linear `roughness * log2(height)` lookup; validate across roughness 0, 0.25, 0.5, 0.75, 1 in controlled HDR environments.
- Keep the existing cosine-convolved diffuse irradiance path, which is already conceptually correct.
- Preserve LDR/HDR and sRGB/linear handling of the current pipeline.
- Move the prefilter to GPU compute only if CPU cost proves problematic in practice; correctness first.

### Deliberately excluded for this step

- Cubemap conversion of the environment pipeline (the equirectangular layout stays unless profiling or quality evidence justifies it).
- Reflection-vector bending toward the normal with roughness (Godot/UE-style); evaluate separately under the step 5 harness before adopting.

### Verification

- White-furnace conservation at every roughness within a documented tolerance.
- Numerical comparison of prefiltered radiance against brute-force GGX convolution from the step 5 reference integrator.
- Visual regression review on converted tables; deviations from step 5 baselines are expected and documented, not treated as failures.

## Step 7 — BRDF energy consistency (implemented)

### Scope

Fix the energy/visibility coupling and Fresnel divergences identified by the audit in `fs_pbr.sc`:

- Separate specular energy allocation from occlusion visibility: `kd` derives from the unoccluded directional specular albedo, while AO/specular occlusion only attenuate radiance, ending the current transfer of occluded specular energy into diffuse energy.
- Adopt the Filament/Godot-style energy-aware colored F90 (`clamp(dot(F0, 16.5), metallic, 1)`) in direct and indirect Fresnel, replacing the implicit white F90.
- Decide the direct-light multiscattering policy explicitly: evaluate view/roughness compensation against the step 5 reference integrator, then either apply it consistently with IBL or document strict single-scatter direct lighting as deliberate.
- Evaluate the diffuse model choice (current Lambert + Fresnel coupling vs Burley vs Lambert + multiscatter compensation) on the harness; do not adopt Burley without evidence it improves the pinball material range.
- Review the specular-AA variance estimators in the same pass: quantization baseline correction for unnormalized normal-map texels at magnification, and a configurable variance cap/scale.

### Deliberately excluded for this step

- New material lobes (clearcoat, anisotropy): step 9.
- Authoring/color-space changes: step 8.

### Verification

- Step 5 harness numerical comparison before/after, with energy conservation demonstrably not regressed.
- Documented visual review of metal and rough-plastic response on the conformance table and at least one converted stock table.

## Step 8 — Texture color-space and authoring conformance (implemented)

### Scope

Establish and enforce a strict PBR texture contract:

- Document the contract in the user-facing docs: base color sRGB with alpha as opacity/coverage; normal linear tangent-space; ORM linear with R=occlusion, G=roughness, B=metallic; emission color encoding explicitly decided (sRGB-authored for glTF/Godot interoperability vs the current forced-linear binding — the decision must be deliberate, validated visually, and applied consistently to existing converted assets).
- Decide the status of the ORM alpha transmission mask against glTF semantics: keep as a documented VPX extension, or move transmission to a dedicated channel/texture.
- Align the conversion tool and the material/part editors with the contract, including UI labels and tooltips.
- Audit and migrate the stock, test, and documentation table assets affected by the emission color-space decision.

### Deliberately excluded for this step

- glTF import/export tooling itself; this step only makes the semantics glTF-compatible on paper and in the asset pipeline.
- Material-level texture slots replacing per-part slots; evaluate as a separate authoring ergonomics change if user feedback justifies it.

### Verification

- Round-trip serialization tests unchanged (no new fields expected) plus visual verification of emission before/after migration.
- Documentation updated; conversion regression tests pass.

## Step 9 — Energy-conserving clearcoat lobe (implemented)

### Scope

Add the clearcoat lobe, the highest-value missing material feature for pinball (playfield coating, plastics, ramps, inserts):

- Serialized material fields for clearcoat amount and roughness, with `.vpx`/`.vpz` round-trip coverage per the repository file-format rules.
- A second isotropic GGX lobe evaluated on the geometric or lightly filtered normal, with configurable or fixed F0 near 0.04.
- Energy-conserving layering: the base layer is attenuated by the clearcoat directional albedo rather than Godot's known non-conserving addition.
- Clearcoat IBL through the split-sum path with its own roughness LOD, and consistent occlusion handling.
- Interaction with the specular-AA system defined in step 7.

### Deliberately excluded for this step

- Anisotropy, sheen, cloth, rim, backlight, and full SSS; see the step 13 outlook.

### Verification

- Harness validation of energy conservation with clearcoat at 0 and 1 across base roughness/metallic.
- Authoring UI coverage and serialization round-trips in both formats.

## Step 10 — PBR ball shading (implemented)

### Scope

Bring the ball into the coherent PBR lighting model:

- A simplified metal/dielectric PBR path for balls sharing the Forward+ light list, environment split-sum, and specular-AA infrastructure.
- Consistent interaction with the Hi-Z reflection chain (the ball as a reflection receiver where feasible) and preservation of its existing role as an occluder.
- Authoring: ball texture/color mapping onto metallic/roughness parameters, with a compatibility default reproducing the legacy look.

### Deliberately excluded for this step

- Anisotropic ball finishes; physically correct sphere reflection distortion beyond what the shared reflection chain provides.

### Verification

- Harness visual comparison plus interactive review; no regression in existing ball shadow/occlusion analytics.

## Step 11 — Hybrid dynamic shadowing and light budget diagnostics (planned)

### Scope

Complement — not replace — the baked static visibility with dynamic occluder coverage, and make budget truncation visible:

- Dynamic shadowing for moving occluders not representable analytically (animated primitives, drop targets, mechanisms): small-scale shadow maps, analytic shape occluders, or GPU ray visibility against a dynamic BVH, chosen after prototyping; layered multiplicatively over the baked static visibility.
- Light budget diagnostics: editor warnings and per-cell overflow visualization when the 256-light/16-per-cell Forward+ budgets or the four-slot bake budget truncate contributions, with contribution-based deterministic ranking instead of insertion order.
- Persistent bake caching across sessions, keyed on the static scene hash, if startup bake time justifies it.

### Deliberately excluded for this step

- General-purpose shadow mapping of the whole scene; the bake remains the primary static-visibility system.

### Verification

- Render tests with moving occluders crossing baked light paths; diagnostics coverage in the inspection UI; startup time measurements with and without cache.

## Step 12 — Diffuse indirect transport probes (planned)

### Scope

Add colored diffuse bounce, the largest remaining lighting gap:

- A low-resolution irradiance probe grid in the playfield/cabinet volume, baked through the existing BVH/spectral-transmission infrastructure.
- Spherical-harmonics or small octahedral irradiance probe storage; bent-normal/AO-aware reconstruction at shading time.
- Runtime modulation by lamp state where the transport is lamp-driven, or static transport as a first iteration.
- Authoring and inspection overlays consistent with the existing bake inspection UI.

### Deliberately excluded for this step

- Full SDFGI-style dynamic GI, glossy indirect transport beyond the existing reflection chain, and multi-bounce iterative convergence beyond one or two documented bounces.

### Verification

- Scene-level comparison captures with colored inserts illuminating nearby surfaces; energy sanity checks under the harness; bake time and memory measurements.

## Step 13 — Later evolutions (outlook, not committed)

Items validated as valuable but deferred behind the steps above, to be re-prioritized after step 12:

- Authored mesh tangents and anisotropic GGX for brushed-metal guides and rails (requires mesh-format and import/export work; the derivative TBN stays as the fallback).
- Thin-surface transmission formalization: thickness map, Beer-Lambert absorption, separation of coverage/transparency/opacity semantics.
- Performance modernization: GPU environment prefiltering, GPU light-grid construction, compressed light records, subgroup/wave clustering optimizations where BGFX backends permit.
- Extended light types (cone/spot emission for flashers, directional light for test scenes), added only when pinball authoring demand is demonstrated, keeping finite emitter radius as a first-class property.
- Extended specular-AA models (LEAN/CLEAN) if minified normal-map artifacts persist after step 7.


## Progress log

- 2026-12-22: renderer specification documents archived; `new-renderer` worktree created from `master`; implementation started.
- 2026-12-22: step 1 completed: data model, authoring UI, Forward+ direct PBR shading, conversion tool, stock/test/docs table conversion, build/test/format validation.
- 2026-12-22: step 2 completed: direct-light thin-surface transmission, transmission authoring, stock/test/docs plastic material curation, conversion regression coverage, build/test/format validation.
- 2026-12-22: step 3 completed: asynchronous static environment occlusion/bent-normal baking, CPU/GPU bake engines, second-UV receiver sampling, basic/PBR shading integration, live inspection UI, focused regression coverage, and build/test validation including the GPU compute comparison tests.
- 2026-12-22: step 4 completed: baked scalar visibility for the four strongest static PBR lights per receiver texel, spherical-emitter penumbra integration, neutral translucent occlusion, slot-aware postprocessing, Forward+ runtime modulation with dynamic light state, bake diagnostics, regression coverage, and end-to-end render validation.
- 2026-12-22: step 4 refined: direct-light occlusion reconstruction changed from point sampling to light-aware bilinear filtering, and renderer inspection gained per-light visibility/slot-assignment overlays, light selection, atlas previews, and an end-to-end overlay render smoke test.
- 2026-12-22: step 4 extended to spectral transmission: tinted transparent plastics now filter baked direct-light visibility by material/texture color and thin-surface transmission masked by ORM alpha; the published visibility atlas, filtered reconstruction, inspection overlay, regression tests, and spectral end-to-end render smoke coverage were updated accordingly.
- 2026-12-26: step 4 slot selection refined: quantized-white visibility is no longer written to bake slots; lower-ranked occluded candidates backfill those slots within the original worst-case per-texel visibility-ray budget, and inspection text now distinguishes missing occlusion records from geometrically outside-influence texels.
- 2026-12-26: step 4 direct-light baking ported to BGFX GPU compute: shared GPU BVH/transmission kernels, spectral occluder textures, exact light-selection/budget rules, row-chunked direct dispatches, readback/postprocess integration, CPU fallback coherence, render diagnostics, and cross-backend shader compilation were added.
- 2026-12-27: initial play-session bakes moved into the final PREPARING startup step after script initialization/session suspension, with loading-frame pumping for GPU progress, startup progress feedback, a render-stall fallback, and end-to-end regression coverage that the bake is already complete when gameplay frames begin.
- 2026-12-28: Forward+ PBR light packing extended to carry authored emitter radius, and direct specular changed to representative-point spherical-area evaluation with energy normalization and partial-emitter horizon handling.
- 2027-01-01: PBR renderer audited against Godot 4.5 Forward+ shading; evolution roadmap (steps 5-13) added from the audit findings.
- 2027-01-01: step 5 implemented: independent CPU reference integrator and numerical conformance harness (tests/misc/test-pbr-reference.cpp), shading term isolation bitmask, sphere-matrix render harness with white furnace/striped environment/isolation scenarios (tests/render/test-pbr-conformance.cpp). The harness immediately caught two production defects, fixed ahead of the shading steps: the DFG LUT visibility integration missed its 1/NoV factor (grazing indirect specular far too dark, max error 0.889 dropping to 0.013 after the fix), and the Fdez-Aguera multiscatter composition missed its Ems factor (directional specular albedo up to 1.8, creating up to 80% energy at rough grazing angles). Recorded baselines of the pre-fix implementation: power-cosine prefilter chain mean relative error against the brute force GGX reference 3.5%/13.6%/30%/52% at roughness 0.125/0.25/0.5/0.75.
- 2027-01-01: step 6 implemented: parallel GGX importance-sampled environment prefilter chain (Monte Carlo half-vector sampling, deterministic Hammersley sequence with per-texel Cranley-Patterson rotation) bound as tex_pbr_env in the PBR shader and the HiZ SSR fallback; the legacy power-cosine chain is retained for the legacy materials it also serves (a deviation from the planned replacement, forced by the dual use of tex_env). Validated against the reference convolution: mean relative error 3-6% across roughness, an order of magnitude below the power-cosine baseline at high roughness; uniform environments preserved exactly. The roughness-to-mip mapping stays the linear roughness * log2(height) lookup, now correct by construction since level k is convolved for exactly the roughness the lookup reads at it. Post-implementation fix: the SSR trace pass's `tex_env` sampler declaration and binding were removed — the step had swapped its environment fallback sampling to `tex_pbr_env`, leaving `tex_env` declared but never sampled; shaderc strips unused samplers and the CPU binding tripped the uniform-validation assert. The GGX chain is the environment fallback for all parts (a per-pixel chain selection by material type was evaluated and not adopted).
- 2027-01-01: step 7 implemented: diffuse energy allocation separated from occlusion visibility (kd from the unoccluded directional specular albedo, ending a measured transfer of up to 97% of the specular energy into the diffuse lobe at grazing occluded angles); energy-aware colored F90 saturate(dot(F0, 16.5)) adopted in direct and indirect Fresnel; direct specular carries the Kulla-Conty/Turquin view-independent multiscatter renormalization read from the DFG LUT; specular AA variance budget capped at 0.25 in alpha2 space with a scale knob, the within-texel storage shortening correction documented as not separable without texture size plumbing. Diffuse model decision: Lambert + Fresnel coupling kept — Burley's grazing retro-reflection benefits rough dielectrics of a kind rare in the pinball material range (mostly smooth plastics and metals), and the existing (1 - F) diffuse attenuation already approximates the same physical coupling; adoption requires evidence on converted tables, none was found compelling in the harness review. Validated by the numerical energy consistency harness: directional specular albedo below 1 over the full parameter grid, white furnace conserved exactly. The render harness executes on GPU-capable machines (the PPR regression test of 2027-01-02 runs it end to end); the conformance table's interactive visual review remains pending.
- 2027-01-01: step 8 implemented: emission textures bound as sRGB authored (they were force-bound as linear data while the material emission color is sRGB, rendering emission maps overbright wherever used; no released content affected, the slot being new with the PBR material type of this branch). The authoring contract is documented in docs/PBR Materials.md — base color and emission sRGB, normal and ORM linear data, ORM alpha as the thin-surface transmission mask (documented VPX extension over glTF, kept for its per-texel authoring) — with per-slot encoding tooltips in the live editor. The conversion tool needed no alignment, not authoring textures.
- 2027-01-01: step 9 implemented: energy-conserving clearcoat. Two serialized fields (amount, roughness) in both file formats with round-trip coverage, authored in the material editor. The shading layers a dielectric coat lobe (F0 fixed at 0.04) over the base, attenuating the base by the coat directional albedo instead of adding on top — improving on the reference implementation's known non-conservation. The coat has its own GGX roughness path end to end: direct lobe, prefiltered environment LOD, DFG split-sum entries. The numerical harness validates the layering algebra (composite directional albedo conserving, zero amount exactly reproducing the base shading).
- 2027-01-01: step 10 implemented: the ball joins the coherent PBR lighting model. Compatibility mapping of the existing authoring: polished chrome steel (metallic, the ball color tinting the reflection — matching the legacy reflection multiplied by the ball color), fixed roughness 0.25 reproducing the legacy Blinn-Phong power of 512, decal scratches widening the lobe instead of the legacy flat reflection reduction. Direct lighting shares the Forward+ clustered light grid with the GGX representative-point evaluation of the scene parts (no baked visibility — balls are dynamic — no transmission, no clearcoat); the reflection radiance (authored reflection map blended with the playfield probe, the ball's established reflection receiver role) is weighted by the split-sum directional albedo with the Fdez-Aguera multiscatter composition, replacing the legacy flat multiply (no view dependence, no energy normalization). The legacy light-array path is kept as the fallback when the PBR pipeline is disabled. Post-implementation fix: the ball shader's `tex_pbr_env` sampler declaration was dropped — never sampled (the probe + authored reflection map already cover the direction sphere), shaderc strips unused samplers and the CPU binding tripped the uniform-validation assert. Deliberately not done: ball shading does not yet read the Hi-Z reflection chain (the playfield probe already covers the local reflection role); diffuse indirect transport awaits step 12. Visual review pending an interactive session.
- 2027-01-02: pixel-projected planar reflections (PPR) of the HiZ SSR chain repaired — the chain produced zero PPR reflections. Root cause: `bgfx::Access::Read` image bindings do not deliver data to shaders declaring UAV-typed image slots (`IMAGE2D_RW`/`UIMAGE2D_RW` compile to RWTexture2D/UAV, while a read access binds SRV-style and the UAV slot stays unbound, `imageLoad` returning 0). The working mip-chain code pairs `Access::Read` with `IMAGE2D_RO` consistently; the PPR chain paired it with RW declarations, so the scatter depth-competition read never matched (no payloads scattered) and the fill pass read zeros. Fixed by rebinding as `Access::ReadWrite` and adding the fill pass's missing `u_pprDepth` binding (a second latent defect: the depth-aware dilation read an unbound slot). Located by texture-swap bisection through the reflection-sources debug view (known-nonzero textures bound at `tex_ssr_ppr` until the empty stage was isolated), since RenderDoc injection fails to launch the process in the implementation environment. The debug view went from 0 PPR pixels to a healthy census (~7100 green/olive on the default table). New render regression test `tests/render/test-ppr-render.cpp` captures the debug view and asserts the PPR pixel mass.
- 2027-01-02: branch rebased onto current master; commit history normalized to a single author. One semantic conflict with upstream (table script made private) fixed via `GetScript()` and folded into the originating commit so every commit stays buildable.
- 2027-01-02: specular-sideband inspection verified working as designed after a user report that the weight view "shows the parts' image": for metals the split-sum weight is albedo-tinted (F0 = base color), so metallic parts legitimately display their unlit appearance (a constant marker written to `gl_FragData[1]` confirmed the sideband path end to end). Noted minor gap: pixels shaded by legacy materials never write the sideband and display the framebuffer clear color.
- 2027-01-02: stock table material curation for the PBR model. `Metal0.2` — metallic-white material shading the painted apron and plunger cover — renamed `Plastic Glossy`: dielectric base with a 0.6 clearcoat lobe carrying the reflectiveness the metal parameter was faking. `Metal0.8` — metallic-white material relying on baked-sheen textures — renamed `Steel`: base color set to the steel F0 (sRGB 200,202,202), and the faking textures (`metal3`, `aluminum`, rail sheen gradients) stripped from every part surface slot; `Metal`-material parts using the same `aluminum` texture were cleaned alike. `PegPlastic*` posts moved to `Plastic Glossy`, including the ones authored on the metallic `Peg` material. Applied to the four shipped templates (blankTable, strippedTable, exampleTable, lightSeqTable).
