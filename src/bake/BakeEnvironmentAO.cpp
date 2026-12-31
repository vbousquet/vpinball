// license:GPLv3+

#include "core/stdafx.h"
#include "bake/BakeEnvironmentAO.h"

#include "utils/color.h"

namespace
{

using Clock = std::chrono::steady_clock;

inline bool IsPowerOfTwo(const uint32_t v) { return v != 0 && (v & (v - 1)) == 0; }

inline uint32_t ReverseBits(uint32_t x)
{
   x = ((x & 0xaaaaaaaau) >> 1) | ((x & 0x55555555u) << 1);
   x = ((x & 0xccccccccu) >> 2) | ((x & 0x33333333u) << 2);
   x = ((x & 0xf0f0f0f0u) >> 4) | ((x & 0x0f0f0f0fu) << 4);
   x = ((x & 0xff00ff00u) >> 8) | ((x & 0x00ff00ffu) << 8);
   return (x >> 16) | (x << 16);
}

inline uint64_t HashU64(uint64_t x)
{
   x += 0x9E3779B97F4A7C15ull;
   x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
   x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
   return x ^ (x >> 31);
}

inline float HashFloat01(const uint64_t x) { return static_cast<float>((HashU64(x) >> 40) & 0xffffffu) * (1.f / 16777216.f); }

inline float NextF32(uint64_t &state)
{
   state = state * 6364136223846793005ull + 1442695040888963407ull;
   return static_cast<float>((state >> 40) & 0xffffffu) * (1.f / 16777216.f);
}

inline void TangentBasis(const float nx, const float ny, const float nz, float &tx, float &ty, float &tz, float &bx, float &by, float &bz)
{
   if (fabsf(nz) < 0.999f)
   {
      tx = ny;
      ty = -nx;
      tz = 0.f;
   }
   else
   {
      tx = 1.f;
      ty = 0.f;
      tz = 0.f;
   }
   const float tl = sqrtf(tx * tx + ty * ty + tz * tz) + 1e-12f;
   tx /= tl;
   ty /= tl;
   tz /= tl;
   bx = ny * tz - nz * ty;
   by = nz * tx - nx * tz;
   bz = nx * ty - ny * tx;
}

inline float Frac(const float x) { return x - floorf(x); }

float ColorChannelAt(const BakeScene::TextureData &texture, const int x, const int y, const int channel)
{
   const std::shared_ptr<const BaseTexture> &bitmap = texture.bitmap;
   const uint8_t *data = bitmap != nullptr ? static_cast<const uint8_t *>(bitmap->datac()) : nullptr;
   if (data == nullptr || x < 0 || y < 0 || x >= static_cast<int>(bitmap->width()) || y >= static_cast<int>(bitmap->height()))
      return 1.f;
   // Extraction canonicalizes textures to four byte channels. Color decoding follows the source
   // color space captured in TextureData; alpha is a linear coverage coefficient in every format.
   const size_t pixel = static_cast<size_t>(y) * bitmap->width() + x;
   const uint8_t v = data[pixel * 4 + channel];
   if (channel < 3 && !texture.linearColor)
      return InvsRGB8(v);
   return static_cast<float>(v) * (1.f / 255.f);
}

void SampleTextureRGBA(const BakeScene::TextureData &texture, const float u, const float v, float rgba[4])
{
   const std::shared_ptr<const BaseTexture> &bitmap = texture.bitmap;
   if (bitmap == nullptr || bitmap->datac() == nullptr || bitmap->width() == 0 || bitmap->height() == 0)
   {
      rgba[0] = rgba[1] = rgba[2] = rgba[3] = 1.f;
      return;
   }

   // Base-color texture sampling uses repeat addressing in the renderer. Keep texel-center
   // bilinear filtering and clamp edge texels after wrapping the sample coordinate.
   const float fu = Frac(u) * static_cast<float>(bitmap->width()) - 0.5f;
   const float fv = Frac(v) * static_cast<float>(bitmap->height()) - 0.5f;
   const int x0 = static_cast<int>(floorf(fu));
   const int y0 = static_cast<int>(floorf(fv));
   const float tx = fu - static_cast<float>(x0);
   const float ty = fv - static_cast<float>(y0);
   const int w = static_cast<int>(bitmap->width());
   const int h = static_cast<int>(bitmap->height());
   const auto wrap = [](int x, const int n)
   {
      x %= n;
      return x < 0 ? x + n : x;
   };
   const int x1 = wrap(x0 + 1, w);
   const int y1 = wrap(y0 + 1, h);
   const int xx0 = wrap(x0, w);
   const int yy0 = wrap(y0, h);
   for (int channel = 0; channel < 4; channel++)
   {
      const float c00 = ColorChannelAt(texture, xx0, yy0, channel);
      const float c10 = ColorChannelAt(texture, x1, yy0, channel);
      const float c01 = ColorChannelAt(texture, xx0, y1, channel);
      const float c11 = ColorChannelAt(texture, x1, y1, channel);
      rgba[channel] = (c00 * (1.f - tx) + c10 * tx) * (1.f - ty) + (c01 * (1.f - tx) + c11 * tx) * ty;
   }
}

float SampleTextureAlpha(const BakeScene::TextureData &texture, const float u, const float v)
{
   float rgba[4];
   SampleTextureRGBA(texture, u, v, rgba);
   return rgba[3];
}

float CoverageAtHit(const BakeScene &scene, const BakeBvh::Hit &hit)
{
   if (hit.tri >= scene.triPartIndex.size())
      return 1.f;
   const uint32_t partIndex = scene.triPartIndex[hit.tri];
   if (partIndex >= scene.parts.size())
      return 1.f;
   const BakeScene::PartSpan &span = scene.parts[partIndex];
   if (!span.occluder)
      return 0.f;

   float materialCoverage = 1.f;
   if (span.materialIndex >= 0 && span.materialIndex < static_cast<int>(scene.materials.size()))
   {
      const BakeScene::MaterialData &material = scene.materials[span.materialIndex];
      materialCoverage = material.opacityActive ? clamp(material.opacity, 0.f, 1.f) : 1.f;
   }

   float textureCoverage = 1.f;
   if (span.baseTextureIndex >= 0 && span.baseTextureIndex < static_cast<int>(scene.textures.size()))
   {
      const uint32_t ia = scene.indices[3 * hit.tri + 0];
      const uint32_t ib = scene.indices[3 * hit.tri + 1];
      const uint32_t ic = scene.indices[3 * hit.tri + 2];
      const Vertex3D_NoTex2 &a = scene.vertices[ia];
      const Vertex3D_NoTex2 &b = scene.vertices[ib];
      const Vertex3D_NoTex2 &c = scene.vertices[ic];
      const float w = 1.f - hit.u - hit.v;
      const float u = w * a.tu + hit.u * b.tu + hit.v * c.tu;
      const float v = w * a.tv + hit.u * b.tv + hit.v * c.tv;
      const BakeScene::TextureData &texture = scene.textures[span.baseTextureIndex];
      textureCoverage = SampleTextureAlpha(texture, u, v);
      if (texture.alphaTestValue > 0.f)
         textureCoverage = textureCoverage < texture.alphaTestValue ? 0.f : 1.f;
   }
   return clamp(materialCoverage * textureCoverage, 0.f, 1.f);
}

bool HitTextureUV(const BakeScene &scene, const BakeBvh::Hit &hit, float &u, float &v)
{
   if (hit.tri >= scene.triPartIndex.size())
      return false;
   const uint32_t ia = scene.indices[3 * hit.tri + 0];
   const uint32_t ib = scene.indices[3 * hit.tri + 1];
   const uint32_t ic = scene.indices[3 * hit.tri + 2];
   const Vertex3D_NoTex2 &a = scene.vertices[ia];
   const Vertex3D_NoTex2 &b = scene.vertices[ib];
   const Vertex3D_NoTex2 &c = scene.vertices[ic];
   const float w = 1.f - hit.u - hit.v;
   u = w * a.tu + hit.u * b.tu + hit.v * c.tu;
   v = w * a.tv + hit.u * b.tv + hit.v * c.tv;
   return true;
}

struct HitTransmission
{
   float r = 1.f, g = 1.f, b = 1.f;
   // The sheet physically transmits light (thin-sheet transmission or translucency), as opposed
   // to an opaque barrier. Used by the receiver self-crossing rule of direct-light visibility.
   bool transmissive = false;
};

// Transmission of a sheet at one of its surface points, factored out of the ray-hit version so
// the same evaluation also serves receiver texels (direct-light backside filtering).
HitTransmission SheetTransmissionAtUV(const BakeScene &scene, const BakeScene::PartSpan &span, const float u, const float v)
{
   HitTransmission result;
   float materialCoverage = 1.f;
   float materialTransmission = 0.f;
   float tintR = 1.f, tintG = 1.f, tintB = 1.f;
   if (span.materialIndex >= 0 && span.materialIndex < static_cast<int>(scene.materials.size()))
   {
      const BakeScene::MaterialData &material = scene.materials[span.materialIndex];
      materialCoverage = material.opacityActive ? clamp(material.opacity, 0.f, 1.f) : 1.f;
      materialTransmission = clamp(material.transmission, 0.f, 1.f);
      tintR = material.baseR;
      tintG = material.baseG;
      tintB = material.baseB;
   }

   float textureCoverage = 1.f;
   constexpr bool hasUV = true;
   if (hasUV && span.baseTextureIndex >= 0 && span.baseTextureIndex < static_cast<int>(scene.textures.size()))
   {
      const BakeScene::TextureData &texture = scene.textures[span.baseTextureIndex];
      float rgba[4];
      SampleTextureRGBA(texture, u, v, rgba);
      textureCoverage = rgba[3];
      if (texture.alphaTestValue > 0.f)
         textureCoverage = textureCoverage < texture.alphaTestValue ? 0.f : 1.f;
      tintR *= rgba[0];
      tintG *= rgba[1];
      tintB *= rgba[2];
   }

   float transmissionMask = 1.f;
   if (hasUV && span.ormTextureIndex >= 0 && span.ormTextureIndex < static_cast<int>(scene.textures.size()))
      transmissionMask = SampleTextureAlpha(scene.textures[span.ormTextureIndex], u, v);

   // Texture alpha is cutout geometry, so holes pass light unfiltered; material opacity is the
   // translucency of a continuous sheet instead, whose transmitted fraction is filtered by the
   // sheet colors exactly like the thin-sheet transmission is (a red translucent plastic does not
   // pass white light). For fully opaque materials this reduces to the coverage-weighted blend.
   const float sheetTransmission = clamp(materialTransmission * transmissionMask, 0.f, 1.f);
   const float sheetPass = clamp((1.f - materialCoverage) + materialCoverage * sheetTransmission, 0.f, 1.f);
   result.transmissive = materialTransmission > 0.f || materialCoverage < 1.f;
   result.r = (1.f - textureCoverage) + textureCoverage * clamp(tintR * sheetPass, 0.f, 1.f);
   result.g = (1.f - textureCoverage) + textureCoverage * clamp(tintG * sheetPass, 0.f, 1.f);
   result.b = (1.f - textureCoverage) + textureCoverage * clamp(tintB * sheetPass, 0.f, 1.f);
   return result;
}

HitTransmission TransmissionAtHit(const BakeScene &scene, const BakeBvh::Hit &hit)
{
   HitTransmission none;
   if (hit.tri >= scene.triPartIndex.size())
      return none;
   const uint32_t partIndex = scene.triPartIndex[hit.tri];
   if (partIndex >= scene.parts.size())
      return none;
   const BakeScene::PartSpan &span = scene.parts[partIndex];
   if (!span.occluder)
      return none;
   float u = 0.f, v = 0.f;
   if (!HitTextureUV(scene, hit, u, v))
      return none;
   return SheetTransmissionAtUV(scene, span, u, v);
}

void ShadingNormalAtHit(const BakeScene &scene, const BakeBvh::Hit &hit, float &nx, float &ny, float &nz)
{
   const uint32_t ia = scene.indices[3 * hit.tri + 0];
   const uint32_t ib = scene.indices[3 * hit.tri + 1];
   const uint32_t ic = scene.indices[3 * hit.tri + 2];
   const Vertex3D_NoTex2 &a = scene.vertices[ia];
   const Vertex3D_NoTex2 &b = scene.vertices[ib];
   const Vertex3D_NoTex2 &c = scene.vertices[ic];
   const float w = 1.f - hit.u - hit.v;
   nx = w * a.nx + hit.u * b.nx + hit.v * c.nx;
   ny = w * a.ny + hit.u * b.ny + hit.v * c.ny;
   nz = w * a.nz + hit.u * b.nz + hit.v * c.nz;
   float len2 = nx * nx + ny * ny + nz * nz;
   if (len2 < 1e-12f)
   {
      const float e1x = b.x - a.x, e1y = b.y - a.y, e1z = b.z - a.z;
      const float e2x = c.x - a.x, e2y = c.y - a.y, e2z = c.z - a.z;
      nx = e1y * e2z - e1z * e2y;
      ny = e1z * e2x - e1x * e2z;
      nz = e1x * e2y - e1y * e2x;
      len2 = nx * nx + ny * ny + nz * nz;
   }
   const float invLen = 1.f / sqrtf(max(len2, 1e-12f));
   nx *= invLen;
   ny *= invLen;
   nz *= invLen;
}

BakeAOSample SampleAOInternal(const BakeScene &scene, const BakeBvh &bvh, const float x, const float y, const float z, const float nx, const float ny, const float nz,
   const uint32_t hemisphereSamples, const uint32_t firstSample, const uint32_t sampleCount, const uint64_t seed, const float surfaceBias, const float maxDistance, const bool stochastic,
   uint32_t *rayCount, bool *hitTranslucent)
{
   if (rayCount)
      *rayCount = 0;
   if (hitTranslucent)
      *hitTranslucent = false;
   if (!IsPowerOfTwo(hemisphereSamples) || hemisphereSamples == 0 || sampleCount == 0)
      return {};

   float tx, ty, tz, bx, by, bz;
   TangentBasis(nx, ny, nz, tx, ty, tz, bx, by, bz);
   const float ox = x + nx * surfaceBias;
   const float oy = y + ny * surfaceBias;
   const float oz = z + nz * surfaceBias;
   const uint64_t sequenceHash = HashU64(seed ^ 0xC2B2AE3D27D4EB4Full);
   uint64_t rngState = sequenceHash ? sequenceHash : 0x9E3779B97F4A7C15ull;
   double visibility = 0.0;
   double bentX = 0.0;
   double bentY = 0.0;
   double bentZ = 0.0;
   uint32_t rays = 0;
   bool translucent = false;

   for (uint32_t sample = 0; sample < sampleCount; sample++)
   {
      const uint32_t sequenceSample = firstSample + sample;
      if (sequenceSample >= hemisphereSamples)
         break;
      float u1, u2;
      if (stochastic)
      {
         u1 = NextF32(rngState);
         u2 = NextF32(rngState);
      }
      else
      {
         // Permuted bit-reversal cosine hemisphere sequence. The per-texel additive scramble
         // decorrelates neighboring texels while preserving the stratified sequence order.
         const uint32_t mask = hemisphereSamples - 1;
         const uint32_t ordered = (sequenceSample + static_cast<uint32_t>(sequenceHash)) & mask;
         u1 = static_cast<float>(ReverseBits(ordered)) * (1.f / 4294967296.0f);
         u2 = Frac((static_cast<float>(sequenceSample) + 0.5f) / static_cast<float>(hemisphereSamples) + HashFloat01(sequenceHash ^ 0xA0761D6478BD642Full));
      }
      const float cosTheta = sqrtf(1.f - u1);
      const float sinTheta = sqrtf(u1);
      const float phi = 2.f * static_cast<float>(M_PI) * u2;
      const float cp = cosf(phi);
      const float sp = sinf(phi);
      const float dx = tx * (sinTheta * cp) + bx * (sinTheta * sp) + nx * cosTheta;
      const float dy = ty * (sinTheta * cp) + by * (sinTheta * sp) + ny * cosTheta;
      const float dz = tz * (sinTheta * cp) + bz * (sinTheta * sp) + nz * cosTheta;
      bool hitPartlyTransparent = false;
      const float transmission = BakeEnvironmentAO::ShadowTransmittance(scene, bvh, Vertex3Ds(ox, oy, oz), Vertex3Ds(dx, dy, dz), maxDistance, &hitPartlyTransparent);
      visibility += transmission;
      bentX += static_cast<double>(dx) * transmission;
      bentY += static_cast<double>(dy) * transmission;
      bentZ += static_cast<double>(dz) * transmission;
      translucent |= hitPartlyTransparent;
      rays++;
   }

   if (rayCount)
      *rayCount = rays;
   if (hitTranslucent)
      *hitTranslucent = translucent;
   BakeAOSample result;
   if (rays != 0)
   {
      const double invRays = 1.0 / static_cast<double>(rays);
      result.visibility = clamp(static_cast<float>(visibility * invRays), 0.f, 1.f);
      result.bentX = static_cast<float>(bentX * invRays);
      result.bentY = static_cast<float>(bentY * invRays);
      result.bentZ = static_cast<float>(bentZ * invRays);
   }
   return result;
}

} // namespace

BakeSpectrum BakeEnvironmentAO::SheetTransmissionAtTexel(const BakeScene &scene, const uint32_t partIndex, const float u, const float v)
{
   if (partIndex >= scene.parts.size())
      return {};
   const HitTransmission transmission = SheetTransmissionAtUV(scene, scene.parts[partIndex], u, v);
   if (!transmission.transmissive)
      return {}; // opaque sheets keep the legacy two-sided lighting unfiltered
   BakeSpectrum result;
   result.r = transmission.r;
   result.g = transmission.g;
   result.b = transmission.b;
   return result;
}

float BakeEnvironmentAO::ShadowTransmittance(
   const BakeScene &scene, const BakeBvh &bvh, const Vertex3Ds &origin, const Vertex3Ds &direction, float maxDistance, bool *hitTranslucent, const uint32_t skipPartIndex)
{
   if (hitTranslucent)
      *hitTranslucent = false;
   if (maxDistance <= 0.f)
      return 1.f;

   constexpr float stepEpsilon = 1e-3f;
   constexpr float transmittanceEpsilon = 0.01f;
   float transmittance = 1.f;
   Vertex3Ds ro = origin;
   float remaining = maxDistance;
   bool receiverSkipped = false;
   for (int crossing = 0; crossing < 8 && remaining > stepEpsilon * 2.f && transmittance > transmittanceEpsilon; crossing++)
   {
      BakeBvh::Hit hit;
      hit.dist = remaining;
      if (!bvh.Intersect(ro, direction, remaining, hit))
         break;
      if (!receiverSkipped && skipPartIndex != 0xffffffffu && hit.tri < scene.triPartIndex.size() && scene.triPartIndex[hit.tri] == skipPartIndex)
      {
         // Direct-light rays toward the back side of a receiver must cross that receiver once without
         // self-shadowing; other parts (and later re-entry into the receiver) still occlude.
         const float advance = hit.dist + stepEpsilon;
         ro.x += direction.x * advance;
         ro.y += direction.y * advance;
         ro.z += direction.z * advance;
         remaining -= advance;
         receiverSkipped = true;
         continue;
      }
      if (hit.dist <= stepEpsilon)
      {
         float hitNX, hitNY, hitNZ;
         ShadingNormalAtHit(scene, hit, hitNX, hitNY, hitNZ);
         if (direction.x * hitNX + direction.y * hitNY + direction.z * hitNZ >= 0.f)
         {
            ro.x += direction.x * stepEpsilon;
            ro.y += direction.y * stepEpsilon;
            ro.z += direction.z * stepEpsilon;
            remaining -= stepEpsilon;
            continue;
         }
      }

      // The passed fraction of a thin sheet includes its transmission: texture alpha only
      // punches holes for the cutout part, while the covered part still passes the transmitted
      // fraction of the material (a clear plastic barely shadows ambient light). For materials
      // without transmission this reduces exactly to the legacy geometric coverage.
      const float coverage = CoverageAtHit(scene, hit);
      float passFraction = 1.f - coverage;
      if (hit.tri < scene.triPartIndex.size())
      {
         const uint32_t partIndex = scene.triPartIndex[hit.tri];
         if (partIndex < scene.parts.size())
         {
            const BakeScene::PartSpan &span = scene.parts[partIndex];
            if (span.occluder && span.materialIndex >= 0 && span.materialIndex < static_cast<int>(scene.materials.size()))
            {
               const BakeScene::MaterialData &material = scene.materials[span.materialIndex];
               const float materialTransmission = clamp(material.transmission, 0.f, 1.f);
               if (materialTransmission > 0.f)
               {
                  const float materialCoverage = material.opacityActive ? clamp(material.opacity, 0.f, 1.f) : 1.f;
                  float textureCoverage = 1.f;
                  float u = 0.f, v = 0.f;
                  const bool hasHitUV = HitTextureUV(scene, hit, u, v);
                  if (hasHitUV && span.baseTextureIndex >= 0 && span.baseTextureIndex < static_cast<int>(scene.textures.size()))
                  {
                     const BakeScene::TextureData &texture = scene.textures[span.baseTextureIndex];
                     textureCoverage = SampleTextureAlpha(texture, u, v);
                     if (texture.alphaTestValue > 0.f)
                        textureCoverage = textureCoverage < texture.alphaTestValue ? 0.f : 1.f;
                  }
                  float transmissionMask = 1.f;
                  if (hasHitUV && span.ormTextureIndex >= 0 && span.ormTextureIndex < static_cast<int>(scene.textures.size()))
                     transmissionMask = SampleTextureAlpha(scene.textures[span.ormTextureIndex], u, v);
                  const float sheetPass = clamp((1.f - materialCoverage) + materialCoverage * materialTransmission * transmissionMask, 0.f, 1.f);
                  passFraction = clamp((1.f - textureCoverage) + textureCoverage * sheetPass, 0.f, 1.f);
               }
            }
         }
      }
      if (passFraction > 0.f && passFraction < 1.f && hitTranslucent)
         *hitTranslucent = true;
      transmittance *= passFraction;
      if (transmittance <= transmittanceEpsilon)
         return 0.f;
      const float advance = hit.dist + stepEpsilon;
      ro.x += direction.x * advance;
      ro.y += direction.y * advance;
      ro.z += direction.z * advance;
      remaining -= advance;
   }
   return clamp(transmittance, 0.f, 1.f);
}

BakeSpectrum BakeEnvironmentAO::ShadowSpectralTransmittance(
   const BakeScene &scene, const BakeBvh &bvh, const Vertex3Ds &origin, const Vertex3Ds &direction, float maxDistance, const uint32_t skipPartIndex)
{
   BakeSpectrum result;
   if (maxDistance <= 0.f)
      return result;

   constexpr float stepEpsilon = 1e-3f;
   constexpr float transmittanceEpsilon = 0.01f;
   Vertex3Ds ro = origin;
   float remaining = maxDistance;
   bool receiverSkipped = false;
   for (int crossing = 0; crossing < 8 && remaining > stepEpsilon * 2.f && max(result.r, max(result.g, result.b)) > transmittanceEpsilon; crossing++)
   {
      BakeBvh::Hit hit;
      hit.dist = remaining;
      if (!bvh.Intersect(ro, direction, remaining, hit))
         break;
      if (!receiverSkipped && skipPartIndex != 0xffffffffu && hit.tri < scene.triPartIndex.size() && scene.triPartIndex[hit.tri] == skipPartIndex)
      {
         // Direct-light rays toward the back side of a receiver cross that receiver once without
         // blocking it: legacy lighting lights both sides of a surface. The receiver sheet still
         // filters its own backside lighting, but at the texel level rather than here — for a flat
         // sheet the light-biased ray never re-intersects it, so the filtering is a property of
         // the texel itself (see BakeDirectLighting). Other parts (and later re-entry into the
         // receiver) occlude normally.
         const float advance = hit.dist + stepEpsilon;
         ro.x += direction.x * advance;
         ro.y += direction.y * advance;
         ro.z += direction.z * advance;
         remaining -= advance;
         receiverSkipped = true;
         continue;
      }
      if (hit.dist <= stepEpsilon)
      {
         float hitNX, hitNY, hitNZ;
         ShadingNormalAtHit(scene, hit, hitNX, hitNY, hitNZ);
         if (direction.x * hitNX + direction.y * hitNY + direction.z * hitNZ >= 0.f)
         {
            ro.x += direction.x * stepEpsilon;
            ro.y += direction.y * stepEpsilon;
            ro.z += direction.z * stepEpsilon;
            remaining -= stepEpsilon;
            continue;
         }
      }

      const HitTransmission crossingTransmission = TransmissionAtHit(scene, hit);
      result.r *= crossingTransmission.r;
      result.g *= crossingTransmission.g;
      result.b *= crossingTransmission.b;
      if (max(result.r, max(result.g, result.b)) <= transmittanceEpsilon)
      {
         result.r = result.g = result.b = 0.f;
         return result;
      }
      const float advance = hit.dist + stepEpsilon;
      ro.x += direction.x * advance;
      ro.y += direction.y * advance;
      ro.z += direction.z * advance;
      remaining -= advance;
   }
   result.r = clamp(result.r, 0.f, 1.f);
   result.g = clamp(result.g, 0.f, 1.f);
   result.b = clamp(result.b, 0.f, 1.f);
   return result;
}

BakeAOSample BakeEnvironmentAO::SampleAOAndBentNormal(const BakeScene &scene, const BakeBvh &bvh, const float x, const float y, const float z, const float nx, const float ny, const float nz,
   const uint32_t hemisphereSamples, const uint64_t seed, const float surfaceBias, const float maxDistance, const bool stochastic, uint32_t *rayCount, bool *hitTranslucent)
{
   return SampleAOInternal(scene, bvh, x, y, z, nx, ny, nz, hemisphereSamples, 0, hemisphereSamples, seed, surfaceBias, maxDistance, stochastic, rayCount, hitTranslucent);
}

float BakeEnvironmentAO::SampleAO(const BakeScene &scene, const BakeBvh &bvh, const float x, const float y, const float z, const float nx, const float ny, const float nz,
   const uint32_t hemisphereSamples, const uint64_t seed, const float surfaceBias, const float maxDistance, const bool stochastic, uint32_t *rayCount, bool *hitTranslucent)
{
   return SampleAOAndBentNormal(scene, bvh, x, y, z, nx, ny, nz, hemisphereSamples, seed, surfaceBias, maxDistance, stochastic, rayCount, hitTranslucent).visibility;
}

BakeAOSample BakeEnvironmentAO::SampleAOAndBentNormalChunk(const BakeScene &scene, const BakeBvh &bvh, const float x, const float y, const float z, const float nx, const float ny,
   const float nz, const uint32_t hemisphereSamples, const uint32_t firstSample, const uint32_t sampleCount, const uint64_t seed, const float surfaceBias, const float maxDistance,
   uint32_t *rayCount, bool *hitTranslucent)
{
   return SampleAOInternal(scene, bvh, x, y, z, nx, ny, nz, hemisphereSamples, firstSample, sampleCount, seed, surfaceBias, maxDistance, false, rayCount, hitTranslucent);
}

float BakeEnvironmentAO::SampleAOChunk(const BakeScene &scene, const BakeBvh &bvh, const float x, const float y, const float z, const float nx, const float ny, const float nz,
   const uint32_t hemisphereSamples, const uint32_t firstSample, const uint32_t sampleCount, const uint64_t seed, const float surfaceBias, const float maxDistance, uint32_t *rayCount,
   bool *hitTranslucent)
{
   return SampleAOAndBentNormalChunk(scene, bvh, x, y, z, nx, ny, nz, hemisphereSamples, firstSample, sampleCount, seed, surfaceBias, maxDistance, rayCount, hitTranslucent).visibility;
}

BakeEnvironmentAOBake BakeEnvironmentAO::Bake(const BakeScene &scene, const BakeUvLayout &uv, const BakeEnvironmentAOOptions &options)
{
   const auto totalStart = Clock::now();
   BakeEnvironmentAOBake result;
   result.width = uv.width;
   result.height = uv.height;
   if (!uv.success)
   {
      result.error = uv.error.empty() ? "invalid bake UV layout"s : uv.error;
      return result;
   }
   if (!IsPowerOfTwo(options.hemisphereSamples) || options.hemisphereSamples == 0)
   {
      result.error = "hemisphere sample count must be a nonzero power of two"s;
      return result;
   }

   const auto rasterStart = Clock::now();
   result.surface = BakeSurface::RasterizeReceivers(uv);
   result.rasterSeconds = std::chrono::duration<double>(Clock::now() - rasterStart).count();
   if (!result.surface.success)
   {
      result.error = result.surface.error;
      return result;
   }

   const auto bakeStart = Clock::now();
   const size_t pixelCount = static_cast<size_t>(uv.width) * uv.height;
   result.bakeData.assign(pixelCount * 4, 255);
   BakeBvh bvh(scene.vertices, scene.indices);

   std::atomic<uint32_t> nextRow { 0 };
   std::atomic<uint64_t> receiverTexels { 0 };
   std::atomic<uint64_t> emittedRays { 0 };
   std::atomic<uint64_t> fullyOpen { 0 };
   std::atomic<uint64_t> fullyOccluded { 0 };
   std::atomic<uint64_t> translucentHits { 0 };
   std::atomic<uint32_t> minAO256 { 255 };
   std::atomic<uint32_t> maxAO256 { 0 };
   std::atomic<uint32_t> rowsDone { 0 };

   const int hardwareThreads = static_cast<int>(std::thread::hardware_concurrency());
   const int threadCount = options.threadCount > 0 ? options.threadCount : std::max(1, hardwareThreads);
   const auto worker = [&]()
   {
      for (;;)
      {
         const uint32_t y = nextRow.fetch_add(1);
         if (y >= uv.height)
            break;
         for (uint32_t x = 0; x < uv.width; x++)
         {
            const size_t pixel = static_cast<size_t>(y) * uv.width + x;
            if (result.surface.coverage[pixel] == 0)
               continue;
            const BakeReceiverTexel &texel = result.surface.texels[pixel];
            uint32_t rays = 0;
            bool translucent = false;
            const BakeAOSample sample = SampleAOAndBentNormal(scene, bvh, texel.x, texel.y, texel.z, texel.nx, texel.ny, texel.nz, options.hemisphereSamples, pixel + 1, options.surfaceBias,
               options.maxDistance, false, &rays, &translucent);
            const uint32_t ao256 = static_cast<uint32_t>(lroundf(sample.visibility * 255.f));
            BakeSurface::EncodeBakeDataRGBA(&result.bakeData[pixel * 4], sample.visibility, sample.bentX, sample.bentY, sample.bentZ, texel.nx, texel.ny, texel.nz);
            receiverTexels++;
            emittedRays += rays;
            fullyOpen += ao256 == 255 ? 1 : 0;
            fullyOccluded += ao256 == 0 ? 1 : 0;
            translucentHits += translucent ? 1 : 0;
            uint32_t oldMin = minAO256.load();
            while (ao256 < oldMin && !minAO256.compare_exchange_weak(oldMin, ao256))
            {
            }
            uint32_t oldMax = maxAO256.load();
            while (ao256 > oldMax && !maxAO256.compare_exchange_weak(oldMax, ao256))
            {
            }
         }
         const uint32_t done = rowsDone.fetch_add(1) + 1;
         if (options.progress)
            options.progress(static_cast<int>(done), static_cast<int>(uv.height));
      }
   };
   vector<std::thread> threads;
   threads.reserve(threadCount);
   for (int i = 0; i < threadCount; i++)
      threads.emplace_back(worker);
   for (std::thread &thread : threads)
      thread.join();
   result.bakeSeconds = std::chrono::duration<double>(Clock::now() - bakeStart).count();

   result.bakeData = BakeSurface::DenoiseBakeData(result.bakeData, result.surface, 2);

   const auto dilationStart = Clock::now();
   BakeSurface::DilateRGBA(result.bakeData, result.surface.coverage, uv.width, uv.height, options.dilationTexels);
   result.dilationSeconds = std::chrono::duration<double>(Clock::now() - dilationStart).count();
   double sumAO = 0.0;
   uint8_t finalMin = 255;
   uint8_t finalMax = 0;
   for (size_t pixel = 0; pixel < pixelCount; pixel++)
   {
      if (result.surface.coverage[pixel] == 0)
         continue;
      const uint8_t v = result.bakeData[pixel * 4 + 3];
      sumAO += static_cast<double>(v) * (1.0 / 255.0);
      finalMin = std::min(finalMin, v);
      finalMax = std::max(finalMax, v);
   }

   result.stats.receiverTexels = receiverTexels;
   result.stats.emittedRays = emittedRays;
   result.stats.fullyOpenTexels = fullyOpen;
   result.stats.fullyOccludedTexels = fullyOccluded;
   result.stats.translucentHits = translucentHits;
   result.stats.meanAO = receiverTexels != 0 ? sumAO / static_cast<double>(receiverTexels) : 0.0;
   result.stats.minAO = receiverTexels != 0 ? static_cast<float>(finalMin) * (1.f / 255.f) : 1.f;
   result.stats.maxAO = receiverTexels != 0 ? static_cast<float>(finalMax) * (1.f / 255.f) : 0.f;
   result.stats.payloadBytes = result.bakeData.size();
   result.success = true;
   result.totalSeconds = std::chrono::duration<double>(Clock::now() - totalStart).count();
   return result;
}
