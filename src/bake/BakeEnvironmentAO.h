// license:GPLv3+

#pragma once

#include "bake/BakeBvh.h"
#include "bake/BakeSurface.h"

// Cosine-weighted static environment visibility bake. AO contains no light state,
// receiver albedo, or environment radiance: it is the raytraced fraction of the cosine-weighted
// hemisphere visible from each receiver texel, together with the mean unoccluded direction
// (the bent normal). Translucent occluders attenuate visibility by their material/texture
// coverage instead of acting as binary blockers.
struct BakeEnvironmentAOOptions
{
   uint32_t hemisphereSamples = 64; // power of two
   float surfaceBias = 0.5f; // VP units
   float maxDistance = 2000.f; // VP units
   uint32_t dilationTexels = 2;
   int threadCount = 0; // 0 = hardware concurrency
   std::function<void(int rowsDone, int rowsTotal)> progress;
};

struct BakeEnvironmentAOStats
{
   uint64_t receiverTexels = 0;
   uint64_t emittedRays = 0;
   uint64_t fullyOpenTexels = 0;
   uint64_t fullyOccludedTexels = 0;
   uint64_t translucentHits = 0;
   double meanAO = 0.0;
   float minAO = 1.f;
   float maxAO = 0.f;
   uint64_t payloadBytes = 0;
};

struct BakeSpectrum
{
   float r = 1.f, g = 1.f, b = 1.f;
};

struct BakeAOSample
{
   float visibility = 0.f;
   float bentX = 0.f; // Unoccluded direction weighted sum per emitted ray (not normalized)
   float bentY = 0.f;
   float bentZ = 0.f;
};

struct BakeEnvironmentAOBake
{
   bool success = false;
   string error;
   uint32_t width = 0;
   uint32_t height = 0;
   vector<uint8_t> bakeData; // width*height dense RGBA8: RGB = encoded bent normal, A = visibility
   BakeReceiverSurface surface;
   BakeEnvironmentAOStats stats;
   double rasterSeconds = 0.0;
   double bakeSeconds = 0.0;
   double dilationSeconds = 0.0;
   double totalSeconds = 0.0;
};

namespace BakeEnvironmentAO
{

// Scalar transmittance along a ray segment through the occluder subset of a bake scene.
float ShadowTransmittance(
   const BakeScene &scene, const BakeBvh &bvh, const Vertex3Ds &origin, const Vertex3Ds &direction, float maxDistance, bool *hitTranslucent = nullptr, uint32_t skipPartIndex = 0xffffffffu);

// Spectral transmittance along the same ray segment. Opaque coverage still blocks the ray, while
// transmissive PBR materials filter it by their base color and thin-surface transmission factor.
BakeSpectrum ShadowSpectralTransmittance(
   const BakeScene &scene, const BakeBvh &bvh, const Vertex3Ds &origin, const Vertex3Ds &direction, float maxDistance, uint32_t skipPartIndex = 0xffffffffu);

// Transmission of the receiver sheet itself at one of its texels. Direct-light uses it to filter
// backside lighting: light reaching the back face of a transmissive sheet (a printed plastic lit
// from below) is filtered by the artwork at the texel, the sheet being infinitely thin.
BakeSpectrum SheetTransmissionAtTexel(const BakeScene &scene, uint32_t partIndex, float u, float v);

// Evaluate cosine-weighted visibility and the unoccluded directional weighted mean at one
// receiver point. The stochastic mode is kept for validation references; production uses the
// deterministic low-discrepancy sequence.
BakeAOSample SampleAOAndBentNormal(const BakeScene &scene, const BakeBvh &bvh, float x, float y, float z, float nx, float ny, float nz, uint32_t hemisphereSamples, uint64_t seed,
   float surfaceBias, float maxDistance, bool stochastic, uint32_t *rayCount = nullptr, bool *hitTranslucent = nullptr);
float SampleAO(const BakeScene &scene, const BakeBvh &bvh, float x, float y, float z, float nx, float ny, float nz, uint32_t hemisphereSamples, uint64_t seed, float surfaceBias,
   float maxDistance, bool stochastic, uint32_t *rayCount = nullptr, bool *hitTranslucent = nullptr);

// Evaluate one deterministic contiguous chunk of the same sequence used by SampleAOAndBentNormal.
// The visibility and bent components are unweighted means of the requested chunk, suitable for
// progressive accumulation scaled by the chunk ray count.
BakeAOSample SampleAOAndBentNormalChunk(const BakeScene &scene, const BakeBvh &bvh, float x, float y, float z, float nx, float ny, float nz, uint32_t hemisphereSamples, uint32_t firstSample,
   uint32_t sampleCount, uint64_t seed, float surfaceBias, float maxDistance, uint32_t *rayCount = nullptr, bool *hitTranslucent = nullptr);
float SampleAOChunk(const BakeScene &scene, const BakeBvh &bvh, float x, float y, float z, float nx, float ny, float nz, uint32_t hemisphereSamples, uint32_t firstSample,
   uint32_t sampleCount, uint64_t seed, float surfaceBias, float maxDistance, uint32_t *rayCount = nullptr, bool *hitTranslucent = nullptr);

// Synchronous complete bake, primarily used by unit tests and small validation scenes. Runtime
// baking uses the progressive scheduler but shares the same sampling/transmission kernels.
BakeEnvironmentAOBake Bake(const BakeScene &scene, const BakeUvLayout &uv, const BakeEnvironmentAOOptions &options = BakeEnvironmentAOOptions());


} // namespace BakeEnvironmentAO
