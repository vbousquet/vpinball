// license:GPLv3+

// Light-aware filtering of the baked direct-light atlas. Slot indices cannot be interpolated:
// the four slots of neighboring texels are independent, so bilinear reconstruction first matches
// the evaluated light in each corner texel, then interpolates the matched spectral visibilities.
// A light absent from a corner keeps the same semantics as the point-sampled path: the unshadowed
// fallback. Spectral visibility is stored in one RGBA texture with a 2x2 sub-texel footprint per
// logical receiver texel. Only the slot matched by the evaluated light is fetched in each corner,
// keeping the live shader state small instead of preloading all four spectral slots.

#ifndef VPX_BAKE_DIRECT_SH
#define VPX_BAKE_DIRECT_SH

void bake_direct_fetch_indices(const vec2 uv, const vec2 atlasSize, out vec2 weight,
   out ivec2 c00, out ivec2 c10, out ivec2 c01, out ivec2 c11,
   out vec4 ids00, out vec4 ids10, out vec4 ids01, out vec4 ids11)
{
   const vec2 size = max(atlasSize, vec2_splat(1.0));
   const vec2 pixel = uv * size - vec2_splat(0.5);
   const vec2 base = floor(pixel);
   weight = pixel - base;
   const ivec2 maxCoord = ivec2(size) - ivec2(1, 1);
   const ivec2 basei = ivec2(base);
   c00 = clamp(basei, ivec2(0, 0), maxCoord);
   c10 = clamp(basei + ivec2(1, 0), ivec2(0, 0), maxCoord);
   c01 = clamp(basei + ivec2(0, 1), ivec2(0, 0), maxCoord);
   c11 = clamp(basei + ivec2(1, 1), ivec2(0, 0), maxCoord);
   ids00 = texelFetch(tex_bake_light_indices, c00, 0) * 255.0;
   ids10 = texelFetch(tex_bake_light_indices, c10, 0) * 255.0;
   ids01 = texelFetch(tex_bake_light_indices, c01, 0) * 255.0;
   ids11 = texelFetch(tex_bake_light_indices, c11, 0) * 255.0;
}

int bake_direct_slot_index(const float packedLightId, const vec4 ids)
{
   if (abs(ids.x - packedLightId) < 0.5)
      return 0;
   if (abs(ids.y - packedLightId) < 0.5)
      return 1;
   if (abs(ids.z - packedLightId) < 0.5)
      return 2;
   if (abs(ids.w - packedLightId) < 0.5)
      return 3;
   return -1;
}

vec3 bake_direct_slot_visibility(const float packedLightId, const vec4 ids, const ivec2 corner)
{
   const int slot = bake_direct_slot_index(packedLightId, ids);
   if (slot < 0)
      return vec3_splat(1.0);
   const int sx = slot == 1 || slot == 3 ? 1 : 0;
   const int sy = slot >= 2 ? 1 : 0;
   return texelFetch(tex_bake_light_occlusion, ivec2(corner.x * 2 + sx, corner.y * 2 + sy), 0).rgb;
}

float bake_direct_slot_presence(const float packedLightId, const vec4 ids)
{
   return bake_direct_slot_index(packedLightId, ids) >= 0 ? 1.0 : 0.0;
}

vec3 bake_direct_filtered_visibility(const float packedLightId, const vec2 weight,
   const ivec2 c00, const ivec2 c10, const ivec2 c01, const ivec2 c11,
   const vec4 ids00, const vec4 ids10, const vec4 ids01, const vec4 ids11)
{
   const vec3 v00 = bake_direct_slot_visibility(packedLightId, ids00, c00);
   const vec3 v10 = bake_direct_slot_visibility(packedLightId, ids10, c10);
   const vec3 v01 = bake_direct_slot_visibility(packedLightId, ids01, c01);
   const vec3 v11 = bake_direct_slot_visibility(packedLightId, ids11, c11);
   return mix(mix(v00, v10, weight.x), mix(v01, v11, weight.x), weight.y);
}

float bake_direct_filtered_presence(const float packedLightId, const vec2 weight,
   const vec4 ids00, const vec4 ids10, const vec4 ids01, const vec4 ids11)
{
   const float p00 = bake_direct_slot_presence(packedLightId, ids00);
   const float p10 = bake_direct_slot_presence(packedLightId, ids10);
   const float p01 = bake_direct_slot_presence(packedLightId, ids01);
   const float p11 = bake_direct_slot_presence(packedLightId, ids11);
   return mix(mix(p00, p10, weight.x), mix(p01, p11, weight.x), weight.y);
}

#endif
