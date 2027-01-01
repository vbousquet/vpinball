# PBR Materials

User-facing authoring contract of the physically based material type introduced by the new renderer. This document is the authoritative reference for how PBR textures are authored, encoded and interpreted; the live editor tooltips of the texture slots repeat the per-slot summary.

## Material model

PBR materials follow the metallic/roughness model familiar from glTF, Godot, Filament and Unreal:

- **Base color**: surface albedo for dielectrics, specular reflectance (F0) for metals. Authored either as the material color or as the base color texture, or both multiplied.
- **Metallic**: 0 for dielectrics (plastics, wood, rubber, printed playfield ink), 1 for metals (chrome, steel, brass). Intermediate values are physically meaningless but tolerated for artistic control.
- **Roughness**: 0 is a perfect mirror, 1 fully diffuse-like. Perceptual linear scale.
- **Occlusion**: baked or authored ambient occlusion strength.
- **Emission**: self-illumination color and intensity, independent of the lighting.
- **Thin surface transmission**: the legacy wrap lighting parameter repurposed as the translucency of thin printed/clear plastics (backlit inserts, flashers under playfield print).

## Texture color space contract

| Slot | Encoding | Content |
|---|---|---|
| Base color texture | **sRGB** authored | Albedo/F0 color; the alpha channel is the opacity/coverage |
| Normal map | **Linear** data | Tangent-space normals, no color gamma |
| ORM map | **Linear** data | R = occlusion, G = roughness, B = metallic; the alpha channel masks thin-surface transmission |
| Emission map | **sRGB** authored | Emission color, multiplied by the material emission color and intensity |

The contract matches glTF for interoperability with standard content creation tools: textures exported for glTF, Godot or Blender's Principled BSDF can be used as is. The one deliberate deviation is the ORM alpha channel: glTF packs occlusion in a separate texture without alpha, while VPX uses the alpha of the ORM texture as the thin-surface transmission mask (where transmission is authored per texel rather than uniformly). This is a documented VPX extension; exporters targeting VPX should write the transmission mask into the ORM alpha, importers ignoring it simply get uniform transmission.

## Authoring notes

- Base color alpha is coverage: at partial alpha the part is see-through and the shading falls back to premultiplied transparency.
- Emission is sRGB authored exactly like the base color: a mid-gray emission texture emits the same perceived brightness as a mid-gray base color reflects. Before this contract was fixed, emission textures were incorrectly bound as linear data, rendering them brighter and more saturated than authored.
- The shading multiplies texture values by the material factors: an ORM texture does not replace the material roughness/metallic/occlusion settings but modulates them per texel.
