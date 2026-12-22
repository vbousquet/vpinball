// license:GPLv3+

#pragma once

#include "bake/BakeEnvironmentAO.h"

// Per-texel direct-light visibility bake. For each receiver texel, the four strongest static PBR
// lights are selected from their runtime irradiance footprint, then their spherical emitter is
// integrated through the same transmission walk as environment occlusion. The result is scalar:
// translucent occluders attenuate but do not tint light in this first implementation.
namespace BakeDirectLighting
{

inline constexpr uint32_t kSlotCount = 4;
inline constexpr uint32_t kEmitterSamples = 16;
inline constexpr uint32_t kMaxBakedLights = 255; // RGBA8 indices store light index + 1, zero means empty

struct TexelResult
{
   uint8_t lightIds[kSlotCount] = { 0, 0, 0, 0 }; // BakeScene light index + 1
   uint8_t visibility[kSlotCount] = { 255, 255, 255, 255 };
   uint32_t influencingLightCount = 0; // positive lights before slot truncation
   uint32_t rays = 0;
};

TexelResult BakeTexel(const BakeScene &scene, const BakeBvh &bvh, const BakeReceiverTexel &texel, uint64_t seed, float surfaceBias);

// Geometry/chart-aware cleanup of the packed slot data. Denoising only mixes a channel between
// texels when both texels assign it to the same light; dilation copies indices and visibility as
// one record so padding texels cannot pair a light id with another texel's visibility.
void PostprocessLightData(vector<uint8_t> &lightIndices, vector<uint8_t> &visibility, const BakeReceiverSurface &surface, int denoiseRadius = 1, uint32_t dilationTexels = 2);

} // namespace BakeDirectLighting
