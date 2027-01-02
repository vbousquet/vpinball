// license:GPLv3+

#include "core/stdafx.h"
#include "bake/BakeScene.h"

#include "core/SceneLayout.h"
#include "meshes/bulbLightMesh.h"
#include "meshes/bulbSocketMesh.h"
#include "parts/Material.h"
#include "parts/bumper.h"
#include "parts/gate.h"
#include "parts/light.h"
#include "parts/pintable.h"
#include "parts/primitive.h"
#include "parts/ramp.h"
#include "parts/rubber.h"
#include "parts/spinner.h"
#include "parts/surface.h"
#include "utils/color.h"

namespace
{

// Extraction-local owner of material/texture deduplication. Keys are live objects only while
// extraction runs; nothing in the resulting BakeScene references them.
class Extractor
{
public:
   explicit Extractor(BakeScene &scene)
      : m_scene(scene)
   {
   }

   int MaterialIndex(const Material *mat)
   {
      if (mat == nullptr)
         return -1;
      const auto it = m_materialMap.find(mat);
      if (it != m_materialMap.end())
         return it->second;
      BakeScene::MaterialData data;
      data.opacity = mat->m_fOpacity;
      data.opacityActive = mat->m_bOpacityActive;
      data.transmission = mat->m_type == Material::MaterialType::PBR ? clamp(mat->m_fWrapLighting, 0.f, 1.f) : 0.f;
      const vec3 base = convertColor(mat->m_cBase);
      data.baseR = base.x;
      data.baseG = base.y;
      data.baseB = base.z;
      const int index = (int)m_scene.materials.size();
      m_scene.materials.push_back(data);
      m_materialMap[mat] = index;
      return index;
   }

   int AddMaterial(const float opacity, const bool opacityActive)
   {
      BakeScene::MaterialData data;
      data.opacity = opacity;
      data.opacityActive = opacityActive;
      m_scene.materials.push_back(data);
      return (int)m_scene.materials.size() - 1;
   }

   int TextureIndex(Texture *tex)
   {
      if (tex == nullptr)
         return -1;
      const auto it = m_textureMap.find(tex);
      if (it != m_textureMap.end())
         return it->second;
      const std::shared_ptr<const BaseTexture> rawBitmap = tex->GetRawBitmap(false, 0);
      const bool linearColor = rawBitmap != nullptr && BaseTexture::IsLinearFormat(rawBitmap->m_format);
      std::shared_ptr<const BaseTexture> bitmap = Canonicalize(rawBitmap);
      if (bitmap == nullptr || bitmap->datac() == nullptr)
         return -1;
      BakeScene::TextureData data;
      data.bitmap = std::move(bitmap);
      data.alphaTestValue = tex->m_alphaTestValue;
      data.linearColor = linearColor;
      const int index = (int)m_scene.textures.size();
      m_scene.textures.push_back(std::move(data));
      m_textureMap[tex] = index;
      return index;
   }

   // Expand to canonical 4-channel 8-bit sRGB, preserving byte values where possible.
   static std::shared_ptr<const BaseTexture> Canonicalize(const std::shared_ptr<const BaseTexture> &bitmap)
   {
      if (bitmap == nullptr || bitmap->datac() == nullptr)
         return nullptr;
      constexpr BaseTexture::Format target = BaseTexture::SRGBA;
      if (bitmap->m_format == target)
         return bitmap;
      int srcChannels = 0;
      switch (bitmap->m_format)
      {
      case BaseTexture::BW: srcChannels = 1; break;
      case BaseTexture::RGB:
      case BaseTexture::SRGB:
      case BaseTexture::SRGB565: srcChannels = 3; break;
      case BaseTexture::RGBA:
      case BaseTexture::SRGBA: srcChannels = 4; break;
      default: return bitmap->Convert(target);
      }
      if (bitmap->m_format == BaseTexture::SRGB565)
         return bitmap->Convert(target); // packed channels need the regular conversion path
      auto out = BaseTexture::Create(bitmap->width(), bitmap->height(), target);
      if (out == nullptr)
         return nullptr;
      const uint8_t *src = static_cast<const uint8_t *>(bitmap->datac());
      uint8_t *dst = static_cast<uint8_t *>(out->data());
      const size_t count = (size_t)bitmap->width() * bitmap->height();
      for (size_t i = 0; i < count; i++, dst += 4)
      {
         if (srcChannels == 1)
         {
            dst[0] = dst[1] = dst[2] = src[i];
            dst[3] = 255;
         }
         else
         {
            dst[0] = src[i * srcChannels];
            dst[1] = src[i * srcChannels + 1];
            dst[2] = src[i * srcChannels + 2];
            dst[3] = srcChannels == 4 ? src[i * srcChannels + 3] : 255;
         }
      }
      return out;
   }

   int AppendTriangles(const IEditable *part, const uint32_t stableKey, const vector<Vertex3D_NoTex2> &verts, const vector<uint32_t> &wideIndices, const vector<Vertex3D_NoTex2> &renderVerts,
      const int submeshOrdinal)
   {
      if (verts.empty() || wideIndices.size() < 3)
         return -1;
      assert(renderVerts.size() == verts.size());
      assert(submeshOrdinal >= 0);

      BakeScene::PartSpan span;
      span.name = part->GetName();
      span.type = part->GetItemType();
      span.stableKey = stableKey;
      span.submeshOrdinal = submeshOrdinal;
      span.firstIndex = (uint32_t)m_scene.indices.size();
      span.firstVertex = (uint32_t)m_scene.vertices.size();
      span.vertexCount = (uint32_t)verts.size();

      const uint32_t vertexBase = span.firstVertex;
      vector<uint32_t> appended;
      appended.reserve(wideIndices.size());
      size_t degenerate = 0;
      for (size_t i = 0; i + 2 < wideIndices.size(); i += 3)
      {
         if (wideIndices[i] >= verts.size() || wideIndices[i + 1] >= verts.size() || wideIndices[i + 2] >= verts.size())
         {
            degenerate += 3;
            continue;
         }
         const Vertex3D_NoTex2 &a = verts[wideIndices[i]];
         const Vertex3D_NoTex2 &b = verts[wideIndices[i + 1]];
         const Vertex3D_NoTex2 &c = verts[wideIndices[i + 2]];
         const float abx = b.x - a.x, aby = b.y - a.y, abz = b.z - a.z;
         const float acx = c.x - a.x, acy = c.y - a.y, acz = c.z - a.z;
         const float cx = aby * acz - abz * acy;
         const float cy = abz * acx - abx * acz;
         const float cz = abx * acy - aby * acx;
         if (cx * cx + cy * cy + cz * cz < 1e-12f)
         {
            degenerate++;
            continue;
         }
         appended.push_back(vertexBase + wideIndices[i]);
         appended.push_back(vertexBase + wideIndices[i + 1]);
         appended.push_back(vertexBase + wideIndices[i + 2]);
      }
      m_scene.stats.degenerateTriangleCount += degenerate;
      if (appended.size() < 3)
         return -1;

      m_scene.vertices.insert(m_scene.vertices.end(), verts.begin(), verts.end());
      m_scene.renderVertices.insert(m_scene.renderVertices.end(), renderVerts.begin(), renderVerts.end());
      m_scene.indices.insert(m_scene.indices.end(), appended.begin(), appended.end());
      span.indexCount = (uint32_t)appended.size();

      const uint32_t spanIndex = (uint32_t)m_scene.parts.size();
      for (uint32_t t = 0; t < span.indexCount / 3; t++)
         m_scene.triPartIndex.push_back(spanIndex);
      m_scene.parts.push_back(span);
      return (int)spanIndex;
   }

   int AppendTriangles(const IEditable *part, const uint32_t stableKey, const vector<Vertex3D_NoTex2> &verts, const vector<WORD> &narrowIndices, const vector<Vertex3D_NoTex2> &renderVerts,
      const int submeshOrdinal)
   {
      vector<uint32_t> wide(narrowIndices.size());
      for (size_t i = 0; i < narrowIndices.size(); i++)
         wide[i] = narrowIndices[i];
      return AppendTriangles(part, stableKey, verts, wide, renderVerts, submeshOrdinal);
   }

   BakeScene &m_scene;
   ankerl::unordered_dense::map<const Material *, int> m_materialMap;
   ankerl::unordered_dense::map<const Texture *, int> m_textureMap;
};

void TransformVertices(vector<Vertex3D_NoTex2> &verts, const Matrix3D &spaceTransform)
{
   for (Vertex3D_NoTex2 &v : verts)
   {
      const Vertex3Ds pos = spaceTransform * Vertex3Ds(v.x, v.y, v.z);
      Vertex3Ds n = spaceTransform.MultiplyVectorNoTranslateNormal(v);
      n.Normalize();
      v.x = pos.x;
      v.y = pos.y;
      v.z = pos.z;
      v.nx = n.x;
      v.ny = n.y;
      v.nz = n.z;
   }
}

void ClassifySpan(BakeScene &scene, const int spanIndex, const bool receiver, const bool occluder)
{
   if (spanIndex < 0)
      return;
   BakeScene::PartSpan &span = scene.parts[spanIndex];
   span.receiver = receiver;
   span.occluder = occluder;
   const size_t triangles = span.indexCount / 3;
   if (receiver)
      scene.stats.receiverTriangleCount += triangles;
   if (occluder)
      scene.stats.occluderTriangleCount += triangles;
}

void ExtractPrimitive(Extractor &ex, Primitive *prim, const uint32_t key)
{
   if (!prim->m_d.m_staticRendering || prim->m_d.m_addBlend)
      return;
   const float primitiveOpacity = clamp(prim->m_d.m_alpha * 0.01f, 0.f, 1.f);
   if (primitiveOpacity <= 0.f)
      return;
   vector<Vertex3D_NoTex2> verts;
   vector<uint32_t> indices;
   prim->ExtractRenderMesh(verts, indices); // already transformed to playfield space
   // Render-space twins are the raw local mesh vertices the render vertex buffer is built from
   // (same count/order as the extraction output), drawn through the primitive's object matrix.
   const vector<Vertex3D_NoTex2> renderVerts = prim->m_mesh.m_vertices;
   const int spanIndex = ex.AppendTriangles(prim, key, verts, indices, renderVerts, 0);
   if (spanIndex < 0)
      return;
   BakeScene::PartSpan &span = ex.m_scene.parts[spanIndex];
   const bool asPlayfield = prim->IsPlayfield();
   const string &materialName = asPlayfield ? prim->m_ptable->m_playfieldMaterial : prim->m_d.m_szMaterial;
   const string &imageName = asPlayfield ? prim->m_ptable->m_image : prim->m_d.m_szImage;
   const Material *const material = prim->m_ptable->GetMaterial(materialName);
   if (primitiveOpacity < 1.f)
   {
      const float materialOpacity = material != nullptr && material->m_bOpacityActive ? material->m_fOpacity : 1.f;
      span.materialIndex = ex.AddMaterial(materialOpacity * primitiveOpacity, true);
      if (material != nullptr)
      {
         const int sourceMaterial = ex.MaterialIndex(material);
         if (sourceMaterial >= 0)
         {
            const float opacity = ex.m_scene.materials[span.materialIndex].opacity;
            const bool opacityActive = ex.m_scene.materials[span.materialIndex].opacityActive;
            ex.m_scene.materials[span.materialIndex] = ex.m_scene.materials[sourceMaterial];
            ex.m_scene.materials[span.materialIndex].opacity = opacity;
            ex.m_scene.materials[span.materialIndex].opacityActive = opacityActive;
         }
      }
   }
   else
      span.materialIndex = ex.MaterialIndex(material);
   span.baseTextureIndex = ex.TextureIndex(prim->m_ptable->GetImage(imageName));
   ClassifySpan(ex.m_scene, spanIndex, true, true);
}

void ExtractRubber(Extractor &ex, Rubber *rubber, const Matrix3D &spaceTransform, const uint32_t key)
{
   if (!rubber->m_d.m_staticRendering)
      return;
   vector<Vertex3D_NoTex2> verts;
   vector<WORD> indices;
   rubber->ExtractRenderMesh(verts, indices);
   const vector<Vertex3D_NoTex2> renderVerts = verts;
   TransformVertices(verts, spaceTransform);
   const int spanIndex = ex.AppendTriangles(rubber, key, verts, indices, renderVerts, 0);
   if (spanIndex < 0)
      return;
   BakeScene::PartSpan &span = ex.m_scene.parts[spanIndex];
   span.materialIndex = ex.MaterialIndex(rubber->m_ptable->GetMaterial(rubber->m_d.m_szMaterial));
   span.baseTextureIndex = ex.TextureIndex(rubber->m_ptable->GetImage(rubber->m_d.m_szImage));
   ClassifySpan(ex.m_scene, spanIndex, true, true);
}

void ExtractRamp(Extractor &ex, Ramp *ramp, const Matrix3D &spaceTransform, const uint32_t key)
{
   vector<Ramp::ExtractedSection> sections;
   ramp->ExtractRenderMesh(sections);
   for (Ramp::ExtractedSection &section : sections)
   {
      const vector<Vertex3D_NoTex2> renderVerts = section.verts;
      TransformVertices(section.verts, spaceTransform);
      const int spanIndex = ex.AppendTriangles(ramp, key, section.verts, section.indices, renderVerts, section.ordinal);
      if (spanIndex < 0)
         continue;
      BakeScene::PartSpan &span = ex.m_scene.parts[spanIndex];
      span.materialIndex = ex.MaterialIndex(ramp->m_ptable->GetMaterial(ramp->m_d.m_szMaterial));
      span.baseTextureIndex = ex.TextureIndex(ramp->m_ptable->GetImage(ramp->m_d.m_szImage));
      // Ramps do not animate. Transparent ramps are dynamically rendered for sorting/blending, but
      // transparency only means they do not write depth: they are still lit and shadowed surfaces,
      // so they are receivers like any other part (and spectral-transmitting occluders as well).
      ClassifySpan(ex.m_scene, spanIndex, true, true);
   }
}

void ExtractSurface(Extractor &ex, Surface *surface, const Matrix3D &spaceTransform, const uint32_t key)
{
   if (surface->m_d.m_droppable)
      return;
   vector<Vertex3D_NoTex2> topBuf, sideBuf;
   vector<WORD> topBottomIndices, sideIndices;
   surface->GenerateMesh(topBuf, sideBuf, topBottomIndices, sideIndices);

   if (surface->m_d.m_topBottomVisible && !topBuf.empty())
   {
      const size_t topVertexCount = topBuf.size() / 3;
      vector<Vertex3D_NoTex2> verts(topBuf.begin(), topBuf.begin() + topVertexCount);
      const vector<Vertex3D_NoTex2> renderVerts = verts;
      TransformVertices(verts, spaceTransform);
      const int spanIndex = ex.AppendTriangles(surface, key, verts, topBottomIndices, renderVerts, 0);
      if (spanIndex >= 0)
      {
         BakeScene::PartSpan &span = ex.m_scene.parts[spanIndex];
         span.materialIndex = ex.MaterialIndex(surface->m_ptable->GetMaterial(surface->m_d.m_szTopMaterial));
         span.baseTextureIndex = ex.TextureIndex(surface->m_ptable->GetImage(surface->m_d.m_szImage));
         ClassifySpan(ex.m_scene, spanIndex, true, true);
      }
   }
   if (surface->m_d.m_sideVisible && !sideBuf.empty())
   {
      vector<Vertex3D_NoTex2> verts = sideBuf;
      const vector<Vertex3D_NoTex2> renderVerts = verts;
      TransformVertices(verts, spaceTransform);
      const int spanIndex = ex.AppendTriangles(surface, key, verts, sideIndices, renderVerts, 1);
      if (spanIndex >= 0)
      {
         BakeScene::PartSpan &span = ex.m_scene.parts[spanIndex];
         span.materialIndex = ex.MaterialIndex(surface->m_ptable->GetMaterial(surface->m_d.m_szSideMaterial));
         span.baseTextureIndex = ex.TextureIndex(surface->m_ptable->GetImage(surface->m_d.m_szSideImage));
         ClassifySpan(ex.m_scene, spanIndex, true, true);
      }
   }
}

void ExtractBumper(Extractor &ex, Bumper *bumper, const Matrix3D &spaceTransform, const uint32_t key)
{
   vector<Bumper::ExtractedPart> subparts;
   bumper->ExtractRestPoseMesh(subparts);
   for (const Bumper::ExtractedPart &sub : subparts)
   {
      if ((sub.part != 0 && sub.part != 3) || sub.verts.empty()) // moving ring/skirt/socket are excluded; keep base and cap
         continue;
      vector<Vertex3D_NoTex2> verts = sub.verts;
      const vector<Vertex3D_NoTex2> renderVerts = verts;
      TransformVertices(verts, spaceTransform);
      const int spanIndex = ex.AppendTriangles(bumper, key, verts, sub.indices, renderVerts, sub.part == 0 ? 0 : 1);
      if (spanIndex < 0)
         continue;
      BakeScene::PartSpan &span = ex.m_scene.parts[spanIndex];
      const string &materialName = sub.part == 0 ? bumper->m_d.m_szBaseMaterial : bumper->m_d.m_szCapMaterial;
      span.materialIndex = ex.MaterialIndex(bumper->m_ptable->GetMaterial(materialName));
      ClassifySpan(ex.m_scene, spanIndex, true, true);
   }
}

void ExtractGate(Extractor &ex, Gate *gate, const Matrix3D &spaceTransform, const uint32_t key)
{
   vector<Vertex3D_NoTex2> verts;
   vector<uint32_t> indices;
   gate->ExtractStaticBracketMesh(verts, indices);
   const vector<Vertex3D_NoTex2> renderVerts = verts;
   TransformVertices(verts, spaceTransform);
   const int spanIndex = ex.AppendTriangles(gate, key, verts, indices, renderVerts, 0);
   if (spanIndex < 0)
      return;
   BakeScene::PartSpan &span = ex.m_scene.parts[spanIndex];
   span.materialIndex = ex.MaterialIndex(gate->m_ptable->GetMaterial(gate->m_d.m_szMaterial));
   ClassifySpan(ex.m_scene, spanIndex, true, true);
}

void ExtractSpinner(Extractor &ex, Spinner *spinner, const Matrix3D &spaceTransform, const uint32_t key)
{
   vector<Vertex3D_NoTex2> verts;
   vector<uint32_t> indices;
   spinner->ExtractStaticBracketMesh(verts, indices);
   const vector<Vertex3D_NoTex2> renderVerts = verts;
   TransformVertices(verts, spaceTransform);
   const int spanIndex = ex.AppendTriangles(spinner, key, verts, indices, renderVerts, 0);
   if (spanIndex < 0)
      return;
   BakeScene::PartSpan &span = ex.m_scene.parts[spanIndex];
   span.materialIndex = ex.MaterialIndex(spinner->m_ptable->GetMaterial(spinner->m_d.m_szMaterial));
   ClassifySpan(ex.m_scene, spanIndex, true, true);
}

template <size_t N> void CopyMeshArray(const Vertex3D_NoTex2 (&src)[N], vector<Vertex3D_NoTex2> &verts, const float scale, const Vertex2D &center, const float z)
{
   verts.resize(N);
   for (size_t i = 0; i < N; i++)
   {
      verts[i] = src[i];
      verts[i].x = src[i].x * scale + center.x;
      verts[i].y = src[i].y * scale + center.y;
      verts[i].z = src[i].z * scale + z;
   }
}

void ExtractLight(Extractor &ex, Light *light, const Matrix3D &spaceTransform, const uint32_t key)
{
   if (!light->m_d.m_showBulbMesh)
      return;
   const float bulbZ = light->m_ptable->GetSurfaceHeight(light->m_d.m_szSurface, light->m_d.m_vCenter.x, light->m_d.m_vCenter.y);

   // Socket: opaque and static in the render path.
   {
      vector<Vertex3D_NoTex2> verts;
      CopyMeshArray(bulbSocket, verts, light->m_d.m_meshRadius, light->m_d.m_vCenter, bulbZ);
      const vector<Vertex3D_NoTex2> renderVerts = verts;
      TransformVertices(verts, spaceTransform);
      vector<WORD> indices(bulbSocketIndices, bulbSocketIndices + bulbSocketNumFaces);
      const int spanIndex = ex.AppendTriangles(light, key, verts, indices, renderVerts, 0);
      if (spanIndex >= 0)
      {
         ex.m_scene.parts[spanIndex].materialIndex = ex.AddMaterial(1.f, false);
         ClassifySpan(ex.m_scene, spanIndex, true, true);
      }
   }

   // Bulb shell: translucent attenuating occluder. Like the other transparent parts, it is still
   // a lit and shadowed surface, so it receives as well.
   {
      vector<Vertex3D_NoTex2> verts;
      CopyMeshArray(bulbLight, verts, light->m_d.m_meshRadius, light->m_d.m_vCenter, bulbZ);
      const vector<Vertex3D_NoTex2> renderVerts = verts;
      TransformVertices(verts, spaceTransform);
      vector<WORD> indices(bulbLightIndices, bulbLightIndices + bulbLightNumFaces);
      const int spanIndex = ex.AppendTriangles(light, key, verts, indices, renderVerts, 1);
      if (spanIndex >= 0)
      {
         ex.m_scene.parts[spanIndex].materialIndex = ex.AddMaterial(0.2f, true);
         ClassifySpan(ex.m_scene, spanIndex, true, true);
      }
   }
}

} // namespace

std::unique_ptr<BakeScene> BakeScene::Extract(PinTable *table)
{
   auto scene = std::make_unique<BakeScene>();
   Extractor ex(*scene);
   uint32_t nextStableKey = 1;

   // The bake targets the playfield action: parts authored in a non-playfield reference space (the
   // VR room and everything grouped with it) are left out entirely, as receivers, occluders and
   // light emitters alike. Triangle-level exclusion by the playfield volume happens after
   // extraction below; light emitters outside it are dropped here directly. The volume is the
   // table rect extruded vertically from one glass height below the playfield (so that lower
   // playfield levels stay in) up to the glass (nothing physical extends beyond it); the
   // horizontal margin covers parts sitting flush on the rect boundary like cabinet walls.
   // (floored so that a degenerate authored glass height cannot strip the whole table volume)
   const float glassHeight = max(max(table->m_glassBottomHeight, table->m_glassTopHeight), INCHESTOVPU(2.f));
   const float volumeMarginXY = INCHESTOVPU(1.f);
   const float volumeMinX = table->m_left - volumeMarginXY;
   const float volumeMaxX = table->m_right + volumeMarginXY;
   const float volumeMinY = table->m_top - volumeMarginXY;
   const float volumeMaxY = table->m_bottom + volumeMarginXY;
   const float volumeMinZ = -glassHeight;
   const float volumeMaxZ = glassHeight;

   for (IEditable *part : table->GetParts())
   {
      const ItemTypeEnum type = part->GetItemType();
      if (type == eItemPartGroup || type == eItemTimer || type == eItemLightSeq || type == eItemTextbox || type == eItemCollection)
         continue;

      const BaseProperty *props = nullptr;
      switch (type)
      {
      case eItemPrimitive: props = &static_cast<Primitive *>(part)->m_d; break;
      case eItemSurface: props = &static_cast<Surface *>(part)->m_d; break;
      case eItemRubber: props = &static_cast<Rubber *>(part)->m_d; break;
      case eItemRamp: props = &static_cast<Ramp *>(part)->m_d; break;
      case eItemBumper: props = &static_cast<Bumper *>(part)->m_d; break;
      case eItemGate: props = &static_cast<Gate *>(part)->m_d; break;
      case eItemSpinner: props = &static_cast<Spinner *>(part)->m_d; break;
      case eItemLight: props = &static_cast<Light *>(part)->m_d; break;
      default: break;
      }
      if (props == nullptr)
      {
         scene->stats.skippedUnsupportedCount++;
         continue;
      }
      if (!props->m_visible)
      {
         scene->stats.skippedInvisibleCount++;
         continue;
      }
      if (part->GetReferenceSpace() != VPX::SpaceReference::Playfield)
      {
         scene->stats.skippedRoomSpaceCount++;
         continue;
      }

      const uint32_t key = nextStableKey++;
      if (scene->partOwners.size() <= key)
      {
         scene->partOwners.resize(key + 1, nullptr);
         scene->partInvSpaceTransforms.resize(key + 1);
      }
      scene->partOwners[key] = part;
      const Matrix3D spaceTransform = table->GetSceneLayout().GetSpaceToPlayfieldTransform(part->GetReferenceSpace()).m_transform;
      scene->partInvSpaceTransforms[key] = Matrix3D::MatrixInverse(spaceTransform);
      if (type == eItemLight)
      {
         const Light *const light = static_cast<const Light *>(part);
         const float intensity = light->m_d.m_intensity * light->m_d.m_intensity_scale;
         if (light->m_d.m_type == LightType::PBR && !light->m_desktopBackdrop && intensity > 0.f && scene->lights.size() < 255)
         {
            BakeScene::LightEntry entry;
            entry.owner = part;
            entry.name = light->GetName();
            const Vertex3Ds pos = spaceTransform * Vertex3Ds(light->m_d.m_vCenter.x, light->m_d.m_vCenter.y, light->GetCurrentHeight());
            entry.posX = pos.x;
            entry.posY = pos.y;
            entry.posZ = pos.z;
            const vec4 color = convertColor(light->m_d.m_color, 1.f);
            entry.colorR = color.x;
            entry.colorG = color.y;
            entry.colorB = color.z;
            entry.intensity = intensity;
            entry.falloff = light->m_d.m_falloff;
            entry.emitterRadius = max(light->m_d.m_lightRadius, 0.f);
            if (pos.x >= volumeMinX && pos.x <= volumeMaxX && pos.y >= volumeMinY && pos.y <= volumeMaxY && pos.z >= volumeMinZ && pos.z <= volumeMaxZ)
               scene->lights.push_back(entry);
         }
      }

      const size_t partsBefore = scene->parts.size();
      switch (type)
      {
      case eItemPrimitive: ExtractPrimitive(ex, static_cast<Primitive *>(part), key); break;
      case eItemRubber: ExtractRubber(ex, static_cast<Rubber *>(part), spaceTransform, key); break;
      case eItemRamp: ExtractRamp(ex, static_cast<Ramp *>(part), spaceTransform, key); break;
      case eItemSurface: ExtractSurface(ex, static_cast<Surface *>(part), spaceTransform, key); break;
      case eItemBumper: ExtractBumper(ex, static_cast<Bumper *>(part), spaceTransform, key); break;
      case eItemGate: ExtractGate(ex, static_cast<Gate *>(part), spaceTransform, key); break;
      case eItemSpinner: ExtractSpinner(ex, static_cast<Spinner *>(part), spaceTransform, key); break;
      case eItemLight: ExtractLight(ex, static_cast<Light *>(part), spaceTransform, key); break;
      default: break;
      }

      const int ormTextureIndex = ex.TextureIndex(table->GetImage(props->m_szORMMap));
      if (ormTextureIndex >= 0)
         for (size_t span = partsBefore; span < scene->parts.size(); span++)
            scene->parts[span].ormTextureIndex = ormTextureIndex;

      if (scene->parts.size() == partsBefore)
         scene->stats.skippedEmptyCount++;
      else
         scene->stats.partCount++;
   }

   // Per-triangle playfield volume filtering. Triangle granularity (rather than whole parts) is
   // required because large meshes regularly straddle the volume boundary: any triangle outside
   // the play area is dropped, inside ones are kept. The centroid test matches how the bake
   // samples the surface: a triangle is baked where its body lies. Vertices of dropped triangles
   // stay in the vertex pool (unreferenced, so inert for raytracing and rasterization) to avoid
   // reindexing the scene; spans left empty are dropped entirely.
   vector<uint32_t> filteredIndices;
   vector<uint32_t> filteredTriPartIndex;
   vector<BakeScene::PartSpan> filteredParts;
   filteredIndices.reserve(scene->indices.size());
   filteredTriPartIndex.reserve(scene->triPartIndex.size());
   filteredParts.reserve(scene->parts.size());
   scene->stats.receiverTriangleCount = 0;
   scene->stats.occluderTriangleCount = 0;
   for (const BakeScene::PartSpan &span : scene->parts)
   {
      const uint32_t newSpanIndex = static_cast<uint32_t>(filteredParts.size());
      const uint32_t firstNewIndex = static_cast<uint32_t>(filteredIndices.size());
      vector<uint32_t> unbakedIndices;
      for (uint32_t index = span.firstIndex; index < span.firstIndex + span.indexCount; index += 3)
      {
         const Vertex3D_NoTex2 &v0 = scene->vertices[scene->indices[index]];
         const Vertex3D_NoTex2 &v1 = scene->vertices[scene->indices[index + 1]];
         const Vertex3D_NoTex2 &v2 = scene->vertices[scene->indices[index + 2]];
         const float cx = (v0.x + v1.x + v2.x) / 3.f;
         const float cy = (v0.y + v1.y + v2.y) / 3.f;
         const float cz = (v0.z + v1.z + v2.z) / 3.f;
         if (cx < volumeMinX || cx > volumeMaxX || cy < volumeMinY || cy > volumeMaxY || cz < volumeMinZ || cz > volumeMaxZ)
         {
            unbakedIndices.push_back(scene->indices[index]);
            unbakedIndices.push_back(scene->indices[index + 1]);
            unbakedIndices.push_back(scene->indices[index + 2]);
            continue;
         }
         filteredIndices.push_back(scene->indices[index]);
         filteredIndices.push_back(scene->indices[index + 1]);
         filteredIndices.push_back(scene->indices[index + 2]);
         filteredTriPartIndex.push_back(newSpanIndex);
      }
      const uint32_t newIndexCount = static_cast<uint32_t>(filteredIndices.size()) - firstNewIndex;
      if (newIndexCount == 0)
      {
         if (span.indexCount != 0)
            scene->stats.skippedOutsidePlayfieldCount++;
         continue;
      }
      BakeScene::PartSpan copy = span;
      copy.firstIndex = firstNewIndex;
      copy.indexCount = newIndexCount;
      copy.unbakedIndices = std::move(unbakedIndices);
      filteredParts.push_back(copy);
      const size_t triangles = newIndexCount / 3;
      if (span.receiver)
         scene->stats.receiverTriangleCount += triangles;
      if (span.occluder)
         scene->stats.occluderTriangleCount += triangles;
   }
   scene->indices = std::move(filteredIndices);
   scene->triPartIndex = std::move(filteredTriPartIndex);
   scene->parts = std::move(filteredParts);

   scene->stats.vertexCount = scene->vertices.size();
   scene->stats.triangleCount = scene->indices.size() / 3;
   scene->stats.lightCount = scene->lights.size();
   return scene;
}

// Content hashing of the extracted scene, used to classify invalidations. The atlas key covers everything
// the UV layout depends on: render-space (pre-transform, pose-independent) vertex positions, connectivity,
// span structure and the per-part scale factors. Rigid moves/rotations leave it unchanged, so the expensive
// xatlas charting/packing can be reused verbatim. The bake key additionally covers everything the raytracing
// depends on: playfield-space positions/normals, occlusion-relevant material and texture data, and the light
// emitter geometry. Shading-only table options (environment scale, exposure, light colors, ...) appear in
// neither, making invalidations caused by them no-ops.
// Memory-bandwidth-bound block mixer: vertex arrays dominate the hashed data volume and are
// contiguous trivially-copyable PODs, so they are mixed as raw 32-byte lanes (4 independent
// multiply chains keep the pipeline busy) instead of per-value rounds.
namespace
{
struct KeyHasher
{
   static constexpr uint64_t kPrime = 0x100000001b3ull;
   uint64_t a = 0xcbf29ce484222325ull, b = 0x9e3779b97f4a7c15ull, c = 0xc2b2ae3d27d4eb4full, d = 0x165667b19e3779f9ull;

   void Mix(uint64_t v)
   {
      a ^= v;
      a *= kPrime;
      a ^= a >> 29;
   }
   template <typename T> void MixPod(const T &v) { Mix(static_cast<uint64_t>(v)); }
   void MixBlock(const void *data, size_t bytes)
   {
      const uint8_t *p = static_cast<const uint8_t *>(data);
      while (bytes >= 32)
      {
         uint64_t w0, w1, w2, w3;
         memcpy(&w0, p, 8);
         memcpy(&w1, p + 8, 8);
         memcpy(&w2, p + 16, 8);
         memcpy(&w3, p + 24, 8);
         a = (a ^ w0) * kPrime;
         b = (b ^ w1) * kPrime;
         c = (c ^ w2) * kPrime;
         d = (d ^ w3) * kPrime;
         p += 32;
         bytes -= 32;
      }
      while (bytes >= 8)
      {
         uint64_t w;
         memcpy(&w, p, 8);
         a = (a ^ w) * kPrime;
         p += 8;
         bytes -= 8;
      }
      if (bytes != 0)
      {
         uint64_t w = 0;
         memcpy(&w, p, bytes);
         a = (a ^ w) * kPrime;
      }
   }
   template <typename T> void MixVector(const vector<T> &v)
   {
      static_assert(std::is_trivially_copyable_v<T>);
      MixPod(v.size());
      if (!v.empty())
         MixBlock(v.data(), v.size() * sizeof(T));
   }
   uint64_t Final() const { return a ^ rotl64(b, 21) ^ rotl64(c, 42) ^ rotl64(d, 13); }
   static constexpr uint64_t rotl64(const uint64_t v, const int bits) { return (v << bits) | (v >> (64 - bits)); }
};

} // namespace

void ComputeBakeKeys(const BakeScene &scene, uint64_t &atlasKey, uint64_t &bakeKey)
{
   KeyHasher atlas;
   atlas.MixVector(scene.renderVertices); // render-space geometry: pose-independent, so rigid moves keep the atlas valid
   atlas.MixVector(scene.indices);
   atlas.MixVector(scene.triPartIndex);
   for (const BakeScene::PartSpan &span : scene.parts)
   {
      atlas.MixPod(span.stableKey);
      atlas.MixPod(span.firstVertex);
      atlas.MixPod(span.vertexCount);
      atlas.MixPod(span.firstIndex);
      atlas.MixPod(span.indexCount);
      atlas.MixPod(span.submeshOrdinal);
      atlas.MixPod(span.receiver ? 1u : 0u);
      atlas.MixPod(span.occluder ? 1u : 0u);
   }
   // Object-to-playfield transforms are rigid with uniform scale. Rotation/translation must not affect the
   // atlas key, but scale changes the surface density, so mix the per-part scale factor (inverse transform
   // column length is the inverse scale, which is equally discriminative).
   for (size_t key = 1; key < scene.partInvSpaceTransforms.size(); key++)
   {
      const Matrix3D &inv = scene.partInvSpaceTransforms[key];
      const float invScale = sqrtf(inv.m[0][0] * inv.m[0][0] + inv.m[1][0] * inv.m[1][0] + inv.m[2][0] * inv.m[2][0]);
      uint32_t bits;
      memcpy(&bits, &invScale, sizeof(uint32_t));
      atlas.Mix(bits);
   }
   atlasKey = atlas.Final();

   KeyHasher bake;
   bake.Mix(atlasKey);
   bake.MixVector(scene.vertices); // playfield-space positions/normals: the actual raytracing scene
   for (const BakeScene::MaterialData &mat : scene.materials)
   {
      const float props[6] = { mat.opacity, mat.opacityActive ? 1.f : 0.f, mat.transmission, mat.baseR, mat.baseG, mat.baseB };
      bake.MixBlock(props, sizeof(props));
   }
   for (const BakeScene::TextureData &tex : scene.textures)
   {
      bake.MixPod(reinterpret_cast<uintptr_t>(tex.bitmap.get()));
      const float props[2] = { tex.alphaTestValue, tex.linearColor ? 1.f : 0.f };
      bake.MixBlock(props, sizeof(props));
   }
   bake.MixPod(scene.lights.size());
   for (const BakeScene::LightEntry &light : scene.lights)
   {
      const float props[6] = { light.posX, light.posY, light.posZ, light.emitterRadius, light.intensity, light.falloff };
      bake.MixBlock(props, sizeof(props));
   }
   bakeKey = bake.Final();
}
