// license:GPLv3+

#include "core/stdafx.h"
#include "bake/BakeDirectLighting.h"

namespace
{

uint64_t SplitMix64(uint64_t &state)
{
   uint64_t z = (state += 0x9E3779B97F4A7C15ull);
   z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
   z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
   return z ^ (z >> 31);
}

float NextF32(uint64_t &state) { return static_cast<float>(SplitMix64(state) >> 40) * static_cast<float>(1.0 / 16777216.0); }

struct Rotation
{
   float x = 0.f, y = 0.f, z = 0.f, w = 1.f;
};

Rotation RotationFromSeed(uint64_t seed)
{
   const float u1 = NextF32(seed);
   const float u2 = NextF32(seed);
   const float u3 = NextF32(seed);
   const float a = sqrtf(1.f - u1);
   const float b = sqrtf(u1);
   const float p2 = 2.f * static_cast<float>(M_PI) * u2;
   const float p3 = 2.f * static_cast<float>(M_PI) * u3;
   Rotation q;
   q.x = a * sinf(p2);
   q.y = a * cosf(p2);
   q.z = b * sinf(p3);
   q.w = b * cosf(p3);
   return q;
}

void Rotate(const Rotation &q, const float x, const float y, const float z, float &outX, float &outY, float &outZ)
{
   const float uvx = q.y * z - q.z * y;
   const float uvy = q.z * x - q.x * z;
   const float uvz = q.x * y - q.y * x;
   const float uuvx = q.y * uvz - q.z * uvy;
   const float uuvy = q.z * uvx - q.x * uvz;
   const float uuvz = q.x * uvy - q.y * uvx;
   outX = x + 2.f * (q.w * uvx + uuvx);
   outY = y + 2.f * (q.w * uvy + uuvy);
   outZ = z + 2.f * (q.w * uvz + uuvz);
}

uint32_t ReverseBits(uint32_t v)
{
   v = ((v & 0x55555555u) << 1) | ((v >> 1) & 0x55555555u);
   v = ((v & 0x33333333u) << 2) | ((v >> 2) & 0x33333333u);
   v = ((v & 0x0F0F0F0Fu) << 4) | ((v >> 4) & 0x0F0F0F0Fu);
   v = ((v & 0x00FF00FFu) << 8) | ((v >> 8) & 0x00FF00FFu);
   return (v << 16) | (v >> 16);
}

uint32_t Log2Exact(const uint32_t v)
{
   uint32_t r = 0;
   while ((1u << (r + 1)) <= v)
      r++;
   return r;
}

void FibonacciSphere(const uint32_t index, const uint32_t count, float &x, float &y, float &z)
{
   const float zz = 1.f - 2.f * (static_cast<float>(index) + 0.5f) / static_cast<float>(count);
   const float rr = sqrtf(max(0.f, 1.f - zz * zz));
   constexpr float goldenAngle = 2.39996322972865332f;
   const float phi = static_cast<float>(index) * goldenAngle;
   x = rr * cosf(phi);
   y = rr * sinf(phi);
   z = zz;
}

BakeSpectrum SampleLightVisibility(
   const BakeScene &scene, const BakeBvh &bvh, const BakeScene::LightEntry &light, const BakeReceiverTexel &texel, const uint64_t seed, const float surfaceBias, uint32_t *rayCount)
{
   if (rayCount)
      *rayCount = 0;
   const uint32_t sampleCount = light.emitterRadius > 1e-5f ? BakeDirectLighting::kEmitterSamples : 1;
   const uint32_t shift = 32 - Log2Exact(BakeDirectLighting::kEmitterSamples);
   const Rotation rotation = RotationFromSeed(seed ^ 0xB5297A4D3F84D5B5ull);
   // Light reaching the back face of the receiver sheet is filtered by the sheet at the texel:
   // the sheet is infinitely thin, so entry and exit coincide with the shaded point — the
   // physical core of backlit printed plastics. Evaluated once, constant across emitter samples.
   const BakeSpectrum sheetTransmission = BakeEnvironmentAO::SheetTransmissionAtTexel(scene, texel.partIndex, texel.tu, texel.tv);
   double visibilityR = 0.0, visibilityG = 0.0, visibilityB = 0.0;
   uint32_t rays = 0;

   for (uint32_t sample = 0; sample < sampleCount; sample++)
   {
      float sx = 0.f, sy = 0.f, sz = 0.f;
      if (sampleCount != 1)
      {
         const uint32_t ordered = ReverseBits(sample) >> shift;
         FibonacciSphere(ordered, sampleCount, sx, sy, sz);
         float rx, ry, rz;
         Rotate(rotation, sx, sy, sz, rx, ry, rz);
         sx = rx;
         sy = ry;
         sz = rz;
      }
      const float ex = light.posX + light.emitterRadius * sx;
      const float ey = light.posY + light.emitterRadius * sy;
      const float ez = light.posZ + light.emitterRadius * sz;
      float wx = ex - texel.x;
      float wy = ey - texel.y;
      float wz = ez - texel.z;
      const float dist2 = wx * wx + wy * wy + wz * wz;
      if (dist2 <= 1e-8f)
         continue;
      const float dist = sqrtf(dist2);
      wx /= dist;
      wy /= dist;
      wz /= dist;

      const float ndotl = texel.nx * wx + texel.ny * wy + texel.nz * wz;
      const bool backSide = ndotl < 0.f;
      const float ox = backSide ? texel.x + wx * surfaceBias : texel.x + texel.nx * surfaceBias;
      const float oy = backSide ? texel.y + wy * surfaceBias : texel.y + texel.ny * surfaceBias;
      const float oz = backSide ? texel.z + wz * surfaceBias : texel.z + texel.nz * surfaceBias;
      // Stop just short of the emitter: the light source itself is not an occluder.
      const BakeSpectrum transmission
         = BakeEnvironmentAO::ShadowSpectralTransmittance(scene, bvh, Vertex3Ds(ox, oy, oz), Vertex3Ds(wx, wy, wz), max(dist - 1.f, 0.f), backSide ? texel.partIndex : 0xffffffffu);
      const float filterR = backSide ? sheetTransmission.r : 1.f;
      const float filterG = backSide ? sheetTransmission.g : 1.f;
      const float filterB = backSide ? sheetTransmission.b : 1.f;
      visibilityR += transmission.r * filterR;
      visibilityG += transmission.g * filterG;
      visibilityB += transmission.b * filterB;
      rays++;
      // The bit-reversed Fibonacci sequence covers the emitter at every power-of-two prefix.
      // Fully open or fully occluded texels usually converge before the complete integration.
      if (sampleCount == BakeDirectLighting::kEmitterSamples && sample == 7
         && ((visibilityR == 0.0 && visibilityG == 0.0 && visibilityB == 0.0) || (visibilityR == 8.0 && visibilityG == 8.0 && visibilityB == 8.0)))
         break;
   }

   if (rayCount)
      *rayCount = rays;
   BakeSpectrum result;
   if (rays != 0)
   {
      const double invRays = 1.0 / static_cast<double>(rays);
      result.r = clamp(static_cast<float>(visibilityR * invRays), 0.f, 1.f);
      result.g = clamp(static_cast<float>(visibilityG * invRays), 0.f, 1.f);
      result.b = clamp(static_cast<float>(visibilityB * invRays), 0.f, 1.f);
   }
   return result;
}

struct LightCandidate
{
   int lightIndex = -1;
   float weight = 0.f;
};

void DilateLightData(vector<uint8_t> &lightIndices, vector<uint8_t> &visibility, const vector<uint8_t> &coverage, const uint32_t width, const uint32_t height, const uint32_t texels)
{
   static constexpr int dx[8] = { -1, 0, 1, -1, 1, -1, 0, 1 };
   static constexpr int dy[8] = { -1, -1, -1, 0, 0, 1, 1, 1 };
   vector<uint8_t> valid = coverage;
   for (uint32_t iteration = 0; iteration < texels; iteration++)
   {
      const vector<uint8_t> srcIndices = lightIndices;
      const vector<uint8_t> srcVisibility = visibility;
      const vector<uint8_t> srcValid = valid;
      vector<uint8_t> nextValid = srcValid;
      for (uint32_t y = 0; y < height; y++)
         for (uint32_t x = 0; x < width; x++)
         {
            const size_t pixel = static_cast<size_t>(y) * width + x;
            if (srcValid[pixel] != 0)
               continue;
            for (int n = 0; n < 8; n++)
            {
               const int nx = static_cast<int>(x) + dx[n];
               const int ny = static_cast<int>(y) + dy[n];
               if (nx < 0 || ny < 0 || nx >= static_cast<int>(width) || ny >= static_cast<int>(height))
                  continue;
               const size_t np = static_cast<size_t>(ny) * width + nx;
               if (srcValid[np] == 0)
                  continue;
               memcpy(&lightIndices[pixel * 4], &srcIndices[np * 4], 4);
               for (uint32_t slot = 0; slot < BakeDirectLighting::kSlotCount; slot++)
                  for (uint32_t channel = 0; channel < BakeDirectLighting::kChannelCount; channel++)
                     visibility[BakeDirectLighting::PackedVisibilityOffset(x, y, width, slot, channel)]
                        = srcVisibility[BakeDirectLighting::PackedVisibilityOffset(static_cast<uint32_t>(nx), static_cast<uint32_t>(ny), width, slot, channel)];
               nextValid[pixel] = 1;
               break;
            }
         }
      valid = std::move(nextValid);
   }
}

} // namespace

BakeDirectLighting::TexelResult BakeDirectLighting::BakeTexel(const BakeScene &scene, const BakeBvh &bvh, const BakeReceiverTexel &texel, const uint64_t seed, const float surfaceBias)
{
   TexelResult result;
   LightCandidate candidates[kMaxBakedLights];
   uint32_t candidateCount = 0;

   for (int lightIndex = 0; lightIndex < static_cast<int>(scene.lights.size()); lightIndex++)
   {
      const BakeScene::LightEntry &light = scene.lights[lightIndex];
      const float dx = light.posX - texel.x;
      const float dy = light.posY - texel.y;
      const float dz = light.posZ - texel.z;
      const float dist2 = dx * dx + dy * dy + dz * dz;
      const float range = max(light.falloff, 1e-4f);
      if (dist2 <= 1e-8f || dist2 >= range * range)
         continue;
      const float invDist = 1.f / sqrtf(dist2);
      const float ndotl = (dx * texel.nx + dy * texel.ny + dz * texel.nz) * invDist;
      // Both sides are ranked: opaque receivers only use the front side, while thin transmissive
      // receivers also consume back-side light. The runtime decides which side applies.
      const float sideWeight = fabs(ndotl);
      if (sideWeight <= 1e-5f)
         continue;
      const float rangeRatio = dist2 / (range * range);
      const float x = clamp(1.f - rangeRatio * rangeRatio, 0.f, 1.f);
      const float luminance = light.colorR * 0.2126f + light.colorG * 0.7152f + light.colorB * 0.0722f;
      const float weight = light.intensity * luminance * sideWeight * (x * x / dist2);
      if (weight <= 1e-8f)
         continue;
      result.influencingLightCount++;
      if (candidateCount < kMaxBakedLights)
         candidates[candidateCount++] = { lightIndex, weight };
   }

   std::sort(
      candidates, candidates + candidateCount, [](const LightCandidate &a, const LightCandidate &b) { return a.weight != b.weight ? a.weight > b.weight : a.lightIndex < b.lightIndex; });

   // White visibility is exactly the missing-slot fallback, so writing it would only consume a slot.
   // Keep looking through lower-ranked candidates instead. The ray budget is the original worst-case
   // cost of four fully integrated emitters; a candidate is evaluated only when even its maximum
   // integration cost cannot exceed that budget, while converged early-out rays are refunded.
   uint32_t slot = 0;
   for (uint32_t candidate = 0; candidate < candidateCount && slot < kSlotCount; candidate++)
   {
      if (result.rays >= kMaxVisibilityRaysPerTexel)
         break;
      const BakeScene::LightEntry &light = scene.lights[candidates[candidate].lightIndex];
      const uint32_t maxRays = light.emitterRadius > 1e-5f ? kEmitterSamples : 1;
      if (result.rays + maxRays > kMaxVisibilityRaysPerTexel)
         continue;

      uint32_t rays = 0;
      const int lightIndex = candidates[candidate].lightIndex;
      const BakeSpectrum visibility = SampleLightVisibility(scene, bvh, light, texel, seed ^ (static_cast<uint64_t>(lightIndex + 1) * 0x9E3779B97F4A7C15ull), surfaceBias, &rays);
      result.evaluatedLightCount++;
      result.rays += rays;

      const uint8_t visibilityR = static_cast<uint8_t>(clamp(static_cast<int>(lroundf(clamp(visibility.r, 0.f, 1.f) * 255.f)), 0, 255));
      const uint8_t visibilityG = static_cast<uint8_t>(clamp(static_cast<int>(lroundf(clamp(visibility.g, 0.f, 1.f) * 255.f)), 0, 255));
      const uint8_t visibilityB = static_cast<uint8_t>(clamp(static_cast<int>(lroundf(clamp(visibility.b, 0.f, 1.f) * 255.f)), 0, 255));
      if (visibilityR == 255 && visibilityG == 255 && visibilityB == 255)
      {
         result.unoccludedLightCount++;
         continue;
      }

      result.lightIds[slot] = static_cast<uint8_t>(lightIndex + 1);
      result.visibility[slot * kChannelCount + 0] = visibilityR;
      result.visibility[slot * kChannelCount + 1] = visibilityG;
      result.visibility[slot * kChannelCount + 2] = visibilityB;
      slot++;
   }
   result.unevaluatedLightCount = result.influencingLightCount - result.evaluatedLightCount;
   return result;
}

void BakeDirectLighting::PostprocessLightData(
   vector<uint8_t> &lightIndices, vector<uint8_t> &visibility, const BakeReceiverSurface &surface, const int denoiseRadius, const uint32_t dilationTexels)
{
   const size_t pixelCount = static_cast<size_t>(surface.width) * surface.height;
   if (!surface.success || lightIndices.size() != pixelCount * 4 || visibility.size() != pixelCount * kSlotCount * kVisibilityBytesPerSlot || surface.coverage.size() != pixelCount
      || surface.texels.size() != pixelCount)
      return;

   if (denoiseRadius > 0)
   {
      vector<uint8_t> filtered = visibility;
      for (uint32_t y = 0; y < surface.height; y++)
         for (uint32_t x = 0; x < surface.width; x++)
         {
            const size_t pixel = static_cast<size_t>(y) * surface.width + x;
            if (surface.coverage[pixel] == 0)
               continue;
            const BakeReceiverTexel &center = surface.texels[pixel];
            double weightedVisibility[kSlotCount][kChannelCount] = {};
            double weightSum[kSlotCount] = {};
            for (int dy = -denoiseRadius; dy <= denoiseRadius; dy++)
               for (int dx = -denoiseRadius; dx <= denoiseRadius; dx++)
               {
                  const int nx = static_cast<int>(x) + dx;
                  const int ny = static_cast<int>(y) + dy;
                  if (nx < 0 || ny < 0 || nx >= static_cast<int>(surface.width) || ny >= static_cast<int>(surface.height))
                     continue;
                  const size_t np = static_cast<size_t>(ny) * surface.width + nx;
                  if (surface.coverage[np] == 0)
                     continue;
                  const BakeReceiverTexel &neighbor = surface.texels[np];
                  const float normalDot = center.nx * neighbor.nx + center.ny * neighbor.ny + center.nz * neighbor.nz;
                  if (normalDot < 0.35f)
                     continue;
                  const float px = center.x - neighbor.x;
                  const float py = center.y - neighbor.y;
                  const float pz = center.z - neighbor.z;
                  const float positionDistance2 = px * px + py * py + pz * pz;
                  const float texelDistance2 = static_cast<float>(dx * dx + dy * dy);
                  const double spatialWeight = exp(-static_cast<double>(texelDistance2) * 0.35);
                  const double positionWeight = exp(-static_cast<double>(positionDistance2) / (2.0 * 8.0 * 8.0));
                  const double normalWeight = pow(static_cast<double>(normalDot), 8.0);
                  const double chartWeight = center.chartIndex == neighbor.chartIndex ? 1.0 : 0.1;
                  const double weight = spatialWeight * positionWeight * normalWeight * chartWeight;
                  for (uint32_t slot = 0; slot < kSlotCount; slot++)
                  {
                     if (lightIndices[pixel * 4 + slot] != lightIndices[np * 4 + slot])
                        continue;
                     for (uint32_t channel = 0; channel < kChannelCount; channel++)
                        weightedVisibility[slot][channel]
                           += weight * static_cast<double>(visibility[PackedVisibilityOffset(static_cast<uint32_t>(nx), static_cast<uint32_t>(ny), surface.width, slot, channel)]);
                     weightSum[slot] += weight;
                  }
               }
            for (uint32_t slot = 0; slot < kSlotCount; slot++)
               if (weightSum[slot] > 1e-8 && lightIndices[pixel * 4 + slot] != 0)
                  for (uint32_t channel = 0; channel < kChannelCount; channel++)
                     filtered[PackedVisibilityOffset(x, y, surface.width, slot, channel)]
                        = static_cast<uint8_t>(clamp(static_cast<int>(lround(weightedVisibility[slot][channel] / weightSum[slot])), 0, 255));
         }
      visibility = std::move(filtered);
   }

   if (dilationTexels != 0)
      DilateLightData(lightIndices, visibility, surface.coverage, surface.width, surface.height, dilationTexels);
}
