// license:GPLv3+

#include "core/stdafx.h"
#include "bake/BakeGpuScene.h"

namespace
{

inline float uintBitsAsFloat(const uint32_t v)
{
   float f;
   memcpy(&f, &v, sizeof(f));
   return f;
}

// Extract the 8-bit alpha of a texel in the same canonicalization as the CPU bake kernel
// (formats without alpha are fully opaque).
uint8_t AlphaByteAt(const BaseTexture &texture, const size_t pixel)
{
   const uint8_t *data = static_cast<const uint8_t *>(texture.datac());
   switch (texture.m_format)
   {
   case BaseTexture::RGBA:
   case BaseTexture::SRGBA: return data[pixel * 4 + 3];
   case BaseTexture::RGBA_FP32:
   {
      const float *f = static_cast<const float *>(texture.datac());
      return static_cast<uint8_t>(clamp(static_cast<int>(lroundf(clamp(f[pixel * 4 + 3], 0.f, 1.f) * 255.f)), 0, 255));
   }
   default: return 255;
   }
}

bool HasAlphaData(const BaseTexture &texture)
{
   return texture.m_format == BaseTexture::RGBA || texture.m_format == BaseTexture::SRGBA || texture.m_format == BaseTexture::RGBA_FP32;
}

// Extract the alpha channel of a texture into a byte array, downscaling by box sampling when
// it exceeds maxSize in either dimension. Returns false when the texture has no meaningful
// alpha content (fully opaque or unsupported format): such textures are exact no-ops for the
// transmission kernel and are not worth atlas space nor sampling time.
bool ExtractAlpha(const BaseTexture &texture, const uint32_t maxSize, vector<uint8_t> &out, uint32_t &outW, uint32_t &outH)
{
   if (!HasAlphaData(texture) || texture.datac() == nullptr || texture.width() == 0 || texture.height() == 0)
      return false;
   const uint32_t srcW = texture.width();
   const uint32_t srcH = texture.height();
   uint32_t scale = 1;
   while ((srcW / scale) > maxSize || (srcH / scale) > maxSize)
      scale *= 2;
   const uint32_t dstW = max(1u, srcW / scale);
   const uint32_t dstH = max(1u, srcH / scale);
   out.resize(static_cast<size_t>(dstW) * dstH);
   bool anyTransparent = false;
   for (uint32_t y = 0; y < dstH; y++)
      for (uint32_t x = 0; x < dstW; x++)
      {
         // Box average over the source footprint, then downscale-nearest behavior is avoided
         // (alpha masks are low frequency; averaging preserves mean coverage of the mask).
         uint32_t sum = 0;
         uint32_t count = 0;
         for (uint32_t sy = y * scale; sy < min((y + 1) * scale, srcH); sy++)
            for (uint32_t sx = x * scale; sx < min((x + 1) * scale, srcW); sx++)
            {
               sum += AlphaByteAt(texture, static_cast<size_t>(sy) * srcW + sx);
               count++;
            }
         const uint8_t a = static_cast<uint8_t>(count != 0 ? (sum + count / 2) / count : 255);
         out[static_cast<size_t>(y) * dstW + x] = a;
         anyTransparent |= a != 255;
      }
   if (!anyTransparent)
      return false;
   outW = dstW;
   outH = dstH;
   return true;
}

} // namespace

BakeGpuSceneData BakeGpuScene::Pack(const BakeScene &scene, const BakeReceiverSurface &surface, const BakeBvh &bvh)
{
   BakeGpuSceneData result;
   const uint32_t width = surface.width;
   const uint32_t height = surface.height;
   const size_t texelCount = surface.coverage.size();
   result.texelCount = static_cast<uint32_t>(texelCount);

   // Receiver texels: positions/normals for all texels, validity flag in the 4th component
   result.texels.resize(texelCount * 8, 0.f);
   for (size_t pixel = 0; pixel < texelCount; pixel++)
   {
      const BakeReceiverTexel &texel = surface.texels[pixel];
      const float valid = surface.coverage[pixel] != 0 ? 1.f : 0.f;
      result.texels[pixel * 8 + 0] = texel.x;
      result.texels[pixel * 8 + 1] = texel.y;
      result.texels[pixel * 8 + 2] = texel.z;
      result.texels[pixel * 8 + 3] = valid;
      result.texels[pixel * 8 + 4] = texel.nx;
      result.texels[pixel * 8 + 5] = texel.ny;
      result.texels[pixel * 8 + 6] = texel.nz;
      result.texels[pixel * 8 + 7] = 0.f;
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

   // Alpha atlas: extract the alpha channel of every texture referenced by an occluder span.
   // Rects are shelf-packed; when the budget does not fit, textures are downscaled further.
   vector<int> textureRects(scene.textures.size(), -1);
   vector<vector<uint8_t>> extracted(scene.textures.size());
   vector<uint32_t> rectW(scene.textures.size(), 0), rectH(scene.textures.size(), 0);
   vector<bool> textureNeeded(scene.textures.size(), false);
   for (const BakeScene::PartSpan &span : scene.parts)
      if (span.occluder && span.baseTextureIndex >= 0 && span.baseTextureIndex < static_cast<int>(scene.textures.size()))
         textureNeeded[span.baseTextureIndex] = true;

   constexpr uint32_t kAtlasMax = 2048;
   for (const uint32_t maxTexSize : { 512u, 256u, 128u })
   {
      for (size_t i = 0; i < scene.textures.size(); i++)
      {
         textureRects[i] = -1;
         extracted[i].clear();
         if (!textureNeeded[i] || scene.textures[i].bitmap == nullptr)
            continue;
         if (!ExtractAlpha(*scene.textures[i].bitmap, maxTexSize, extracted[i], rectW[i], rectH[i]))
            extracted[i].clear();
      }
      // Shelf packing with rows limited to the atlas width
      uint32_t shelfX = 0, shelfY = 0, shelfH = 0;
      uint32_t rectCount = 0;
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
         rectCount++;
      }
      const uint32_t usedHeight = shelfY + shelfH;
      if (!overflow)
      {
         // Commit the atlas: RGBA8 with alpha replicated in all channels
         result.alphaAtlasWidth = kAtlasMax;
         result.alphaAtlasHeight = max(1u, usedHeight);
         result.alphaAtlas.assign(static_cast<size_t>(kAtlasMax) * result.alphaAtlasHeight * 4, 255);
         result.alphaRects.clear();
         uint32_t rectIndex = 0;
         for (const uint32_t texIndex : order)
         {
            textureRects[texIndex] = static_cast<int>(rectIndex++);
            result.alphaRects.push_back(static_cast<float>(rectX[texIndex]));
            result.alphaRects.push_back(static_cast<float>(rectY[texIndex]));
            result.alphaRects.push_back(static_cast<float>(rectW[texIndex]));
            result.alphaRects.push_back(static_cast<float>(rectH[texIndex]));
            for (uint32_t y = 0; y < rectH[texIndex]; y++)
               for (uint32_t x = 0; x < rectW[texIndex]; x++)
               {
                  const uint8_t a = extracted[texIndex][static_cast<size_t>(y) * rectW[texIndex] + x];
                  const size_t dst = (static_cast<size_t>(rectY[texIndex] + y) * kAtlasMax + rectX[texIndex] + x) * 4;
                  result.alphaAtlas[dst + 0] = a;
                  result.alphaAtlas[dst + 1] = a;
                  result.alphaAtlas[dst + 2] = a;
                  result.alphaAtlas[dst + 3] = a;
               }
         }
         (void)rectCount;
         break;
      }
      if (maxTexSize == 128u)
      {
         result.error = "Occluder texture alpha data exceeds the GPU bake atlas budget"s;
         // Not fatal: textures that did not fit are treated as opaque (rect index -1)
         PLOGW << result.error;
      }
   }

   // Part attribute table: effective material opacity, alpha test, alpha rect, occluder flag
   result.parts.resize(scene.parts.size() * 4, 0.f);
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
      int rectIndex = -1;
      if (span.baseTextureIndex >= 0 && span.baseTextureIndex < static_cast<int>(scene.textures.size()))
      {
         alphaTest = scene.textures[span.baseTextureIndex].alphaTestValue;
         rectIndex = textureRects[span.baseTextureIndex];
      }
      result.parts[i * 4 + 0] = opacity;
      result.parts[i * 4 + 1] = alphaTest;
      result.parts[i * 4 + 2] = static_cast<float>(rectIndex);
      result.parts[i * 4 + 3] = span.occluder ? 1.f : 0.f;
   }
   // Guarantee at least one entry in arrays the shader always reads through a valid index path
   if (result.alphaRects.empty())
      result.alphaRects.assign(4, 0.f);
   if (result.alphaAtlas.empty())
   {
      result.alphaAtlasWidth = 1;
      result.alphaAtlasHeight = 1;
      result.alphaAtlas.assign(4, 255);
   }
   if (result.nodes.empty())
      result.nodes.assign(8, 0.f);
   if (result.triIndices.empty())
      result.triIndices.assign(4, 0.f);

   (void)width;
   (void)height;
   result.success = true;
   return result;
}
