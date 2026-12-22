// license:GPLv3+

// Light-aware filtering of the baked direct-light atlas. Slot indices cannot be interpolated:
// the four slots of neighboring texels are independent, so bilinear reconstruction first matches
// the evaluated light in each corner texel, then interpolates the matched visibilities. A light
// absent from a corner keeps the same semantics as the point-sampled path: the unshadowed fallback.

#ifndef VPX_BAKE_DIRECT_SH
#define VPX_BAKE_DIRECT_SH

void bake_direct_fetch_corners(const vec2 uv, const vec2 atlasSize, out vec2 weight,
   out vec4 ids00, out vec4 ids10, out vec4 ids01, out vec4 ids11,
   out vec4 vis00, out vec4 vis10, out vec4 vis01, out vec4 vis11)
{
   const vec2 size = max(atlasSize, vec2_splat(1.0));
   const vec2 pixel = uv * size - vec2_splat(0.5);
   const vec2 base = floor(pixel);
   weight = pixel - base;
   const ivec2 maxCoord = ivec2(size) - ivec2(1, 1);
   const ivec2 basei = ivec2(base);
   const ivec2 c00 = clamp(basei, ivec2(0, 0), maxCoord);
   const ivec2 c10 = clamp(basei + ivec2(1, 0), ivec2(0, 0), maxCoord);
   const ivec2 c01 = clamp(basei + ivec2(0, 1), ivec2(0, 0), maxCoord);
   const ivec2 c11 = clamp(basei + ivec2(1, 1), ivec2(0, 0), maxCoord);
   ids00 = texelFetch(tex_bake_light_indices, c00, 0) * 255.0;
   ids10 = texelFetch(tex_bake_light_indices, c10, 0) * 255.0;
   ids01 = texelFetch(tex_bake_light_indices, c01, 0) * 255.0;
   ids11 = texelFetch(tex_bake_light_indices, c11, 0) * 255.0;
   vis00 = texelFetch(tex_bake_light_occlusion, c00, 0);
   vis10 = texelFetch(tex_bake_light_occlusion, c10, 0);
   vis01 = texelFetch(tex_bake_light_occlusion, c01, 0);
   vis11 = texelFetch(tex_bake_light_occlusion, c11, 0);
}

float bake_direct_slot_visibility(const float packedLightId, const vec4 ids, const vec4 visibility)
{
   if (abs(ids.x - packedLightId) < 0.5)
      return visibility.x;
   if (abs(ids.y - packedLightId) < 0.5)
      return visibility.y;
   if (abs(ids.z - packedLightId) < 0.5)
      return visibility.z;
   if (abs(ids.w - packedLightId) < 0.5)
      return visibility.w;
   return 1.0;
}

float bake_direct_slot_presence(const float packedLightId, const vec4 ids)
{
   return abs(ids.x - packedLightId) < 0.5 || abs(ids.y - packedLightId) < 0.5 || abs(ids.z - packedLightId) < 0.5 || abs(ids.w - packedLightId) < 0.5 ? 1.0 : 0.0;
}

float bake_direct_filtered_visibility(const float packedLightId, const vec2 weight,
   const vec4 ids00, const vec4 ids10, const vec4 ids01, const vec4 ids11,
   const vec4 vis00, const vec4 vis10, const vec4 vis01, const vec4 vis11)
{
   const float v00 = bake_direct_slot_visibility(packedLightId, ids00, vis00);
   const float v10 = bake_direct_slot_visibility(packedLightId, ids10, vis10);
   const float v01 = bake_direct_slot_visibility(packedLightId, ids01, vis01);
   const float v11 = bake_direct_slot_visibility(packedLightId, ids11, vis11);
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
