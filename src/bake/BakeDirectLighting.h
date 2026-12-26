// license:GPLv3+

#pragma once

#include "bake/BakeEnvironmentAO.h"

// Per-texel direct-light visibility bake. For each receiver texel, static PBR lights are ranked
// from their runtime irradiance footprint, then evaluated in that order through the spectral
// transmission walk. Candidates whose quantized visibility is white are omitted: the missing-slot
// runtime fallback is already white, so lower-ranked occluded candidates can use the slots instead.
// Transparent plastics attenuate and tint all three color channels independently; the runtime light
// color/state remains fully dynamic.
namespace BakeDirectLighting
{

inline constexpr uint32_t kSlotCount = 4;
inline constexpr uint32_t kEmitterSamples = 16;
inline constexpr uint32_t kMaxVisibilityRaysPerTexel = kSlotCount * kEmitterSamples; // preserves the original four-slot worst-case integration budget
inline constexpr uint32_t kMaxBakedLights = 255; // RGBA8 indices store light index + 1, zero means empty
inline constexpr uint32_t kChannelCount = 3;
inline constexpr uint32_t kVisibilityBytesPerSlot = 4; // RGBA8: spectral RGB plus one spare byte

// Packed visibility textures use a 2x2 sub-texel footprint per receiver texel, one RGBA8 sub-texel
// per light slot. This keeps the texture dimension at most twice the logical atlas dimension while
// storing the spectral transmittance of every slot in a format supported by all BGFX backends.
inline size_t PackedVisibilityOffset(const uint32_t x, const uint32_t y, const uint32_t width, const uint32_t slot, const uint32_t channel)
{
   const size_t tx = static_cast<size_t>(x) * 2 + (slot & 1u);
   const size_t ty = static_cast<size_t>(y) * 2 + (slot >> 1);
   return (ty * static_cast<size_t>(width) * 2 + tx) * kVisibilityBytesPerSlot + channel;
}

struct TexelResult
{
   uint8_t lightIds[kSlotCount] = { 0, 0, 0, 0 }; // BakeScene light index + 1
   uint8_t visibility[kSlotCount * kChannelCount] = { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 }; // slot-major RGB
   uint32_t influencingLightCount = 0; // positive lights before slot/ray-budget truncation
   uint32_t evaluatedLightCount = 0; // candidates whose visibility was integrated
   uint32_t unevaluatedLightCount = 0; // positive candidates not integrated because the slots or ray budget were exhausted
   uint32_t unoccludedLightCount = 0; // evaluated candidates omitted because their quantized visibility is white
   uint32_t rays = 0;
};

TexelResult BakeTexel(const BakeScene &scene, const BakeBvh &bvh, const BakeReceiverTexel &texel, uint64_t seed, float surfaceBias);

// Geometry/chart-aware cleanup of the packed slot data. Denoising only mixes a channel between
// texels when both texels assign it to the same light; dilation copies indices and visibility as
// one record so padding texels cannot pair a light id with another texel's visibility.
void PostprocessLightData(vector<uint8_t> &lightIndices, vector<uint8_t> &visibility, const BakeReceiverSurface &surface, int denoiseRadius = 1, uint32_t dilationTexels = 2);

} // namespace BakeDirectLighting
