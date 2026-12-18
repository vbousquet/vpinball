// license:GPLv3+

#pragma once

#include "core/ieditable.h"
#include "renderer/Texture.h"

class PinTable;

// Immutable playfield-space snapshot of the static table geometry used by CPU bake workers.
// The scene intentionally stores copied names/keys and shared immutable texture bitmaps, but no
// live part, table, or renderer pointers.
struct BakeScene
{
   struct MaterialData
   {
      float opacity = 1.f;
      bool opacityActive = false;
   };

   struct TextureData
   {
      std::shared_ptr<const BaseTexture> bitmap;
      float alphaTestValue = -1.f; // negative means disabled, matching Texture::m_alphaTestValue
   };

   struct PartSpan
   {
      string name;
      ItemTypeEnum type = eItemInvalid;
      uint32_t stableKey = 0; // extraction-local logical part key, shared by split spans of one part
      int materialIndex = -1;
      int baseTextureIndex = -1;
      bool receiver = false;
      bool occluder = false;
      uint32_t firstVertex = 0;
      uint32_t vertexCount = 0;
      uint32_t firstIndex = 0;
      uint32_t indexCount = 0;
   };

   struct Stats
   {
      size_t partCount = 0;
      size_t vertexCount = 0;
      size_t triangleCount = 0;
      size_t receiverTriangleCount = 0;
      size_t occluderTriangleCount = 0;
      size_t degenerateTriangleCount = 0;
      size_t skippedInvisibleCount = 0;
      size_t skippedUnsupportedCount = 0;
      size_t skippedEmptyCount = 0;
      vector<string> unsupportedPartNames;
   };

   vector<Vertex3D_NoTex2> vertices;
   vector<uint32_t> indices;
   vector<uint32_t> triPartIndex; // per triangle, index into parts
   vector<PartSpan> parts;
   vector<MaterialData> materials;
   vector<TextureData> textures;
   Stats stats;

   static std::unique_ptr<BakeScene> Extract(PinTable *table);
};
