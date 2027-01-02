// license:GPLv3+

#pragma once

#include "core/ieditable.h"
#include "renderer/Texture.h"

class PinTable;

// Immutable playfield-space snapshot of the static table geometry used by CPU bake workers.
// The scene intentionally stores copied names/keys and shared immutable texture bitmaps, but no
// live part, table, or renderer pointers. The only exceptions are the part owner pointers in
// partOwners, which are extraction-transient keying data: they are only ever compared for
// equality (never dereferenced) when bake-aware render meshes are published on the game thread.
struct BakeScene
{
   struct MaterialData
   {
      float opacity = 1.f;
      bool opacityActive = false;
      float transmission = 0.f; // thin-surface light transmission (PBR wrap lighting)
      float baseR = 1.f, baseG = 1.f, baseB = 1.f; // linear-shading material tint
   };

   struct TextureData
   {
      std::shared_ptr<const BaseTexture> bitmap;
      float alphaTestValue = -1.f; // negative means disabled, matching Texture::m_alphaTestValue
      bool linearColor = false; // canonicalized byte colors are linear when true, sRGB-encoded otherwise
   };

   struct PartSpan
   {
      string name;
      ItemTypeEnum type = eItemInvalid;
      uint32_t stableKey = 0; // extraction-local logical part key, shared by split spans of one part
      int materialIndex = -1;
      int baseTextureIndex = -1;
      int ormTextureIndex = -1;
      bool receiver = false;
      bool occluder = false;
      int submeshOrdinal = 0; // per-part-type submesh identifier, shared between extraction and render binding
      uint32_t firstVertex = 0;
      uint32_t vertexCount = 0;
      uint32_t firstIndex = 0;
      uint32_t indexCount = 0;
      // Scene vertex indices of the span's triangles excluded from the bake by the playfield volume
      // filter (3 per triangle). They are not receivers, but they are still part of the render mesh:
      // the bake-aware render copies append them with a sentinel bake UV so they render unbaked
      // (no occlusion, no bent normal, no baked direct shadows) instead of being dropped.
      vector<uint32_t> unbakedIndices;
   };

   struct LightEntry
   {
      // Extraction-transient owner, only compared for equality when the runtime light list is built.
      const IEditable *owner = nullptr;
      string name;
      float posX = 0.f, posY = 0.f, posZ = 0.f;
      float colorR = 1.f, colorG = 1.f, colorB = 1.f;
      float intensity = 0.f;
      float falloff = 1.f;
      float emitterRadius = 0.f;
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
      size_t skippedRoomSpaceCount = 0;
      size_t skippedOutsidePlayfieldCount = 0;
      size_t lightCount = 0;
      vector<string> unsupportedPartNames;
   };

   vector<Vertex3D_NoTex2> vertices;
   // Render-space twin of 'vertices' (same count/order): positions/normals/uv0 exactly as the
   // part's own render mesh produces them, before object-to-playfield space transforms. Bake-aware
   // render mesh copies are built from these so swapping them in is visually invariant.
   vector<Vertex3D_NoTex2> renderVertices;
   // Extraction-transient logical part owners, indexed by stableKey (index 0 is unused).
   vector<const IEditable *> partOwners;
   // Inverse of each part's reference-space to playfield-space transform, indexed by stableKey.
   // Used to convert playfield-space baked bent normals back to the part's shading frame. Since
   // scene layout transforms are rigid with uniform scale, direction vectors can be transformed
   // with this matrix and renormalized (the uniform inverse scale does not affect directions).
   vector<Matrix3D> partInvSpaceTransforms;
   vector<uint32_t> indices;
   vector<uint32_t> triPartIndex; // per triangle, index into parts
   vector<PartSpan> parts;
   vector<MaterialData> materials;
   vector<TextureData> textures;
   vector<LightEntry> lights; // static emitter parameters of PBR lights, indexed as the runtime bake light index
   Stats stats;

   static std::unique_ptr<BakeScene> Extract(PinTable *table);
};

// Content hashing of an extracted scene, used by the bake runtime to classify invalidations. The atlas key
// covers everything the UV layout depends on (render-space shapes, connectivity, span structure, per-part
// scale): rigid moves/rotations leave it unchanged. The bake key additionally covers everything the
// raytracing depends on (playfield-space positions/normals, occluder materials/textures, light emitters).
// Shading-only table options appear in neither, making the invalidations they cause no-ops.
void ComputeBakeKeys(const BakeScene &scene, uint64_t &atlasKey, uint64_t &bakeKey);
