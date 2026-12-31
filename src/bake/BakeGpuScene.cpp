// license:GPLv3+

#include "core/stdafx.h"
#include "bake/BakeGpuScene.h"

#include "utils/color.h"

namespace
{

inline float uintBitsAsFloat(const uint32_t v)
{
   float f;
   memcpy(&f, &v, sizeof(f));
   return f;
}

inline float DecodeColorByte(const uint8_t v, const bool linearColor) { return linearColor ? static_cast<float>(v) * (1.f / 255.f) : InvsRGB8(v); }

// Extract a texture into linear RGB + linear coverage alpha bytes, downscaling by box sampling
// when it exceeds maxSize in either dimension. BakeScene extraction canonicalizes every bitmap
// to four byte channels; RGB bytes are still source-color-space encoded and are linearized here.
bool ExtractTextureRGBA(const BakeScene::TextureData &texture, const uint32_t maxSize, vector<uint8_t> &out, uint32_t &outW, uint32_t &outH, bool &hasAlphaVariation, bool &hasColorVariation)
{
   const std::shared_ptr<const BaseTexture> &bitmap = texture.bitmap;
   if (bitmap == nullptr || bitmap->datac() == nullptr || bitmap->width() == 0 || bitmap->height() == 0)
      return false;
   const uint32_t srcW = bitmap->width();
   const uint32_t srcH = bitmap->height();
   uint32_t scale = 1;
   while ((srcW / scale) > maxSize || (srcH / scale) > maxSize)
      scale *= 2;
   const uint32_t dstW = max(1u, srcW / scale);
   const uint32_t dstH = max(1u, srcH / scale);
   out.resize(static_cast<size_t>(dstW) * dstH * 4);
   hasAlphaVariation = false;
   hasColorVariation = false;
   const uint8_t *src = static_cast<const uint8_t *>(bitmap->datac());
   for (uint32_t y = 0; y < dstH; y++)
      for (uint32_t x = 0; x < dstW; x++)
      {
         double sum[4] = {};
         uint32_t count = 0;
         for (uint32_t sy = y * scale; sy < min((y + 1) * scale, srcH); sy++)
            for (uint32_t sx = x * scale; sx < min((x + 1) * scale, srcW); sx++)
            {
               const uint8_t *const pixel = src + (static_cast<size_t>(sy) * srcW + sx) * 4;
               for (int channel = 0; channel < 4; channel++)
                  sum[channel] += channel < 3 ? DecodeColorByte(pixel[channel], texture.linearColor) : static_cast<double>(pixel[channel]) * (1.0 / 255.0);
               count++;
            }
         uint8_t *const dst = out.data() + (static_cast<size_t>(y) * dstW + x) * 4;
         for (int channel = 0; channel < 4; channel++)
         {
            const uint8_t v = static_cast<uint8_t>(count != 0 ? clamp(static_cast<int>(lround(sum[channel] * (255.0 / count))), 0, 255) : 255);
            dst[channel] = v;
            if (channel < 3)
               hasColorVariation |= v != 255;
            else
               hasAlphaVariation |= v != 255;
         }
      }
   outW = dstW;
   outH = dstH;
   return true;
}

} // namespace

BakeGpuSceneData BakeGpuScene::Pack(const BakeScene &scene, const BakeReceiverSurface &surface, const BakeBvh &bvh)
{
   BakeGpuSceneData result;
   const size_t texelCount = surface.coverage.size();
   result.texelCount = static_cast<uint32_t>(texelCount);

   // Receiver texels: positions/normals for all texels, validity flag in the 4th component,
   // receiver part index in the 8th (direct-light back-side self-crossing exemption), mesh
   // texture UV in the 9th/10th (receiver sheet transmission of backside lighting).
   result.texels.resize(texelCount * 12, 0.f);
   for (size_t pixel = 0; pixel < texelCount; pixel++)
   {
      const BakeReceiverTexel &texel = surface.texels[pixel];
      const float valid = surface.coverage[pixel] != 0 ? 1.f : 0.f;
      result.texels[pixel * 12 + 0] = texel.x;
      result.texels[pixel * 12 + 1] = texel.y;
      result.texels[pixel * 12 + 2] = texel.z;
      result.texels[pixel * 12 + 3] = valid;
      result.texels[pixel * 12 + 4] = texel.nx;
      result.texels[pixel * 12 + 5] = texel.ny;
      result.texels[pixel * 12 + 6] = texel.nz;
      result.texels[pixel * 12 + 7] = static_cast<float>(texel.partIndex);
      result.texels[pixel * 12 + 8] = texel.tu;
      result.texels[pixel * 12 + 9] = texel.tv;
   }

   // Scene vertices: position+uv / normal interleaved as vec4 pairs
   const size_t vertexCount = scene.vertices.size();
   result.vertices.resize(vertexCount * 8, 0.f);
   for (size_t i = 0; i < vertexCount; i++)
   {
      const Vertex3D_NoTex2 &v = scene.vertices[i];
      result.vertices[i * 8 + 0] = v.x;
      result.vertices[i * 8 + 1] = v.y;
      result.vertices[i * 8 + 2] = v.z;
      result.vertices[i * 8 + 3] = v.tu;
      result.vertices[i * 8 + 4] = v.nx;
      result.vertices[i * 8 + 5] = v.ny;
      result.vertices[i * 8 + 6] = v.nz;
      result.vertices[i * 8 + 7] = v.tv;
   }

   // Triangles: vertex indices + part index as uint bits
   const size_t triangleCount = scene.indices.size() / 3;
   result.triangleCount = static_cast<uint32_t>(triangleCount);
   result.triangles.resize(triangleCount * 4, 0.f);
   for (size_t tri = 0; tri < triangleCount; tri++)
   {
      result.triangles[tri * 4 + 0] = uintBitsAsFloat(scene.indices[tri * 3 + 0]);
      result.triangles[tri * 4 + 1] = uintBitsAsFloat(scene.indices[tri * 3 + 1]);
      result.triangles[tri * 4 + 2] = uintBitsAsFloat(scene.indices[tri * 3 + 2]);
      result.triangles[tri * 4 + 3] = uintBitsAsFloat(tri < scene.triPartIndex.size() ? scene.triPartIndex[tri] : 0u);
   }

   // BVH nodes + triangle reordering (4 uints packed per vec4 entry)
   vector<uint32_t> triOrder;
   bvh.ExportGpuData(result.nodes, triOrder);
   result.triIndices.resize((triOrder.size() + 3) / 4 * 4, 0.f);
   for (size_t i = 0; i < triOrder.size(); i++)
      result.triIndices[i] = uintBitsAsFloat(triOrder[i]);

   // Texture atlas: extract every texture referenced by an occluder as either base color/alpha
   // or ORM transmission mask. RGB is stored linear so the compute shader directly evaluates
   // the same spectral transmission equation as the CPU reference.
   vector<int> textureRects(scene.textures.size(), -1);
   vector<vector<uint8_t>> extracted(scene.textures.size());
   vector<uint32_t> rectW(scene.textures.size(), 0), rectH(scene.textures.size(), 0);
   vector<bool> baseUse(scene.textures.size(), false), tintUse(scene.textures.size(), false), ormUse(scene.textures.size(), false);
   for (const BakeScene::PartSpan &span : scene.parts)
   {
      if (!span.occluder)
         continue;
      float transmission = 0.f;
      if (span.materialIndex >= 0 && span.materialIndex < static_cast<int>(scene.materials.size()))
         transmission = clamp(scene.materials[span.materialIndex].transmission, 0.f, 1.f);
      if (span.baseTextureIndex >= 0 && span.baseTextureIndex < static_cast<int>(scene.textures.size()))
      {
         baseUse[span.baseTextureIndex] = true;
         tintUse[span.baseTextureIndex] = tintUse[span.baseTextureIndex] || transmission > 0.f;
      }
      if (span.ormTextureIndex >= 0 && span.ormTextureIndex < static_cast<int>(scene.textures.size()))
         ormUse[span.ormTextureIndex] = true;
   }

   constexpr uint32_t kAtlasMax = 2048;
   for (const uint32_t maxTexSize : { 512u, 256u, 128u })
   {
      for (size_t i = 0; i < scene.textures.size(); i++)
      {
         textureRects[i] = -1;
         extracted[i].clear();
         if ((!baseUse[i] && !ormUse[i]) || scene.textures[i].bitmap == nullptr)
            continue;
         bool hasAlphaVariation = false;
         bool hasColorVariation = false;
         if (!ExtractTextureRGBA(scene.textures[i], maxTexSize, extracted[i], rectW[i], rectH[i], hasAlphaVariation, hasColorVariation))
         {
            extracted[i].clear();
            continue;
         }
         // Drop exact no-ops: opaque white base textures without a transmissive user, and
         // fully white ORM transmission masks. A texture can still be needed through the other use.
         const bool neededAsBase = baseUse[i] && (hasAlphaVariation || (tintUse[i] && hasColorVariation));
         const bool neededAsOrm = ormUse[i] && hasAlphaVariation;
         if (!neededAsBase && !neededAsOrm)
            extracted[i].clear();
      }

      // Shelf packing with rows limited to the atlas width
      uint32_t shelfX = 0, shelfY = 0, shelfH = 0;
      bool overflow = false;
      vector<uint32_t> rectX(scene.textures.size(), 0), rectY(scene.textures.size(), 0);
      vector<uint32_t> order;
      for (size_t i = 0; i < scene.textures.size(); i++)
         if (!extracted[i].empty())
            order.push_back(static_cast<uint32_t>(i));
      std::sort(order.begin(), order.end(), [&](const uint32_t a, const uint32_t b) { return rectH[a] > rectH[b]; });
      for (const uint32_t texIndex : order)
      {
         const uint32_t w = rectW[texIndex];
         const uint32_t h = rectH[texIndex];
         if (shelfX + w > kAtlasMax)
         {
            shelfY += shelfH;
            shelfX = 0;
            shelfH = 0;
         }
         if (shelfY + h > kAtlasMax || w > kAtlasMax)
         {
            overflow = true;
            break;
         }
         rectX[texIndex] = shelfX;
         rectY[texIndex] = shelfY;
         shelfX += w;
         shelfH = max(shelfH, h);
      }
      const uint32_t usedHeight = shelfY + shelfH;
      if (!overflow)
      {
         result.textureAtlasWidth = kAtlasMax;
         result.textureAtlasHeight = max(1u, usedHeight);
         result.textureAtlas.assign(static_cast<size_t>(kAtlasMax) * result.textureAtlasHeight * 4, 255);
         result.textureRects.clear();
         uint32_t rectIndex = 0;
         for (const uint32_t texIndex : order)
         {
            textureRects[texIndex] = static_cast<int>(rectIndex++);
            result.textureRects.push_back(static_cast<float>(rectX[texIndex]));
            result.textureRects.push_back(static_cast<float>(rectY[texIndex]));
            result.textureRects.push_back(static_cast<float>(rectW[texIndex]));
            result.textureRects.push_back(static_cast<float>(rectH[texIndex]));
            for (uint32_t y = 0; y < rectH[texIndex]; y++)
               for (uint32_t x = 0; x < rectW[texIndex]; x++)
               {
                  const size_t src = (static_cast<size_t>(y) * rectW[texIndex] + x) * 4;
                  const size_t dst = (static_cast<size_t>(rectY[texIndex] + y) * kAtlasMax + rectX[texIndex] + x) * 4;
                  memcpy(result.textureAtlas.data() + dst, extracted[texIndex].data() + src, 4);
               }
         }
         break;
      }
      if (maxTexSize == 128u)
      {
         result.error = "Occluder texture data exceeds the GPU bake atlas budget"s;
         // Not fatal: textures that did not fit are treated as inactive (rect index -1)
         PLOGW << result.error;
      }
   }

   // Part attribute table. The first entry preserves the environment-bake contract; the second
   // carries the spectral transmission inputs used by the direct-light kernel.
   result.parts.resize(scene.parts.size() * 8, 0.f);
   for (size_t i = 0; i < scene.parts.size(); i++)
   {
      const BakeScene::PartSpan &span = scene.parts[i];
      float opacity = 1.f;
      if (span.materialIndex >= 0 && span.materialIndex < static_cast<int>(scene.materials.size()))
      {
         const BakeScene::MaterialData &material = scene.materials[span.materialIndex];
         opacity = material.opacityActive ? clamp(material.opacity, 0.f, 1.f) : 1.f;
      }
      float alphaTest = -1.f;
      int baseRectIndex = -1;
      if (span.baseTextureIndex >= 0 && span.baseTextureIndex < static_cast<int>(scene.textures.size()))
      {
         alphaTest = scene.textures[span.baseTextureIndex].alphaTestValue;
         baseRectIndex = textureRects[span.baseTextureIndex];
      }
      int ormRectIndex = -1;
      if (span.ormTextureIndex >= 0 && span.ormTextureIndex < static_cast<int>(scene.textures.size()))
         ormRectIndex = textureRects[span.ormTextureIndex];
      result.parts[i * 8 + 0] = opacity;
      result.parts[i * 8 + 1] = alphaTest;
      result.parts[i * 8 + 2] = static_cast<float>(baseRectIndex);
      result.parts[i * 8 + 3] = span.occluder ? 1.f : 0.f;
      result.parts[i * 8 + 4] = static_cast<float>(span.materialIndex);
      result.parts[i * 8 + 5] = static_cast<float>(ormRectIndex);
   }

   // Materials: thin-surface transmission factor and linear base tint.
   result.materials.resize(max<size_t>(scene.materials.size(), 1) * 4, 0.f);
   for (size_t i = 0; i < scene.materials.size(); i++)
   {
      const BakeScene::MaterialData &material = scene.materials[i];
      result.materials[i * 4 + 0] = clamp(material.transmission, 0.f, 1.f);
      result.materials[i * 4 + 1] = material.baseR;
      result.materials[i * 4 + 2] = material.baseG;
      result.materials[i * 4 + 3] = material.baseB;
   }

   // Static PBR lights. Runtime light color is dynamic, so only the static selection weight
   // intensity*luminance(color) is packed with the emitter geometry and falloff.
   result.lights.resize(max<size_t>(scene.lights.size(), 1) * 8, 0.f);
   for (size_t i = 0; i < scene.lights.size(); i++)
   {
      const BakeScene::LightEntry &light = scene.lights[i];
      const float luminance = light.colorR * 0.2126f + light.colorG * 0.7152f + light.colorB * 0.0722f;
      result.lights[i * 8 + 0] = light.posX;
      result.lights[i * 8 + 1] = light.posY;
      result.lights[i * 8 + 2] = light.posZ;
      result.lights[i * 8 + 3] = light.emitterRadius;
      result.lights[i * 8 + 4] = light.intensity * luminance;
      result.lights[i * 8 + 5] = light.falloff;
   }

   // Guarantee at least one entry in arrays the shader always reads through a valid index path
   if (result.textureRects.empty())
      result.textureRects.assign(4, 0.f);
   if (result.textureAtlas.empty())
   {
      result.textureAtlasWidth = 1;
      result.textureAtlasHeight = 1;
      result.textureAtlas.assign(4, 255);
   }
   if (result.nodes.empty())
      result.nodes.assign(8, 0.f);
   if (result.triIndices.empty())
      result.triIndices.assign(4, 0.f);

   result.lightCount = static_cast<uint32_t>(scene.lights.size());
   result.success = true;
   return result;
}
