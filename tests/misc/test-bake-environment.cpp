// license:GPLv3+

#include "core/stdafx.h"
#include "../vpx-test.h"

#include "bake/BakeEnvironmentAO.h"
#include "bake/BakeUV.h"
#include "parts/pintable.h"
#include "parts/primitive.h"
#include "parts/surface.h"
#include "math/dragpoint.h"
#include "renderer/AOMode.h"

#include "doctest.h"

namespace
{

void AppendCard(BakeScene &scene, const float z, const float opacity, const bool opacityActive, const char *name)
{
   BakeScene::MaterialData material;
   material.opacity = opacity;
   material.opacityActive = opacityActive;
   const int materialIndex = static_cast<int>(scene.materials.size());
   scene.materials.push_back(material);

   BakeScene::PartSpan part;
   part.name = name;
   part.type = eItemPrimitive;
   part.stableKey = static_cast<uint32_t>(scene.parts.size() + 1);
   part.materialIndex = materialIndex;
   part.receiver = true;
   part.occluder = true;
   part.firstVertex = static_cast<uint32_t>(scene.vertices.size());
   part.vertexCount = 4;
   part.firstIndex = static_cast<uint32_t>(scene.indices.size());
   part.indexCount = 6;

   constexpr float halfSize = 100.f;
   const uint32_t base = static_cast<uint32_t>(scene.vertices.size());
   scene.vertices.push_back({ -halfSize, -halfSize, z, 0.f, 0.f, -1.f, 0.f, 0.f });
   scene.vertices.push_back({ halfSize, -halfSize, z, 0.f, 0.f, -1.f, 1.f, 0.f });
   scene.vertices.push_back({ halfSize, halfSize, z, 0.f, 0.f, -1.f, 1.f, 1.f });
   scene.vertices.push_back({ -halfSize, halfSize, z, 0.f, 0.f, -1.f, 0.f, 1.f });
   scene.indices.insert(scene.indices.end(), { base, base + 1, base + 2, base, base + 2, base + 3 });
   const uint32_t partIndex = static_cast<uint32_t>(scene.parts.size());
   scene.triPartIndex.insert(scene.triPartIndex.end(), { partIndex, partIndex });
   scene.parts.push_back(part);
}

BakeScene MakeCardScene(const float opacity, const bool opacityActive, const int cardCount = 1)
{
   BakeScene scene;
   for (int i = 0; i < cardCount; i++)
      AppendCard(scene, 20.f + static_cast<float>(i) * 15.f, opacity, opacityActive, "Card");
   return scene;
}

BakeScene MakeGroundScene()
{
   BakeScene scene;
   AppendCard(scene, 0.f, 1.f, false, "Ground");
   scene.parts[0].name = "Ground";
   // Scale the ground down for a compact test atlas.
   for (Vertex3D_NoTex2 &v : scene.vertices)
   {
      v.x *= 0.05f;
      v.y *= 0.05f;
      v.nz = 1.f;
   }
   return scene;
}

} // namespace

TEST_CASE("Bake AO mode encoding")
{
   CHECK(DecodeAOMode(false, false) == AOMode::Static);
   CHECK(DecodeAOMode(true, false) == AOMode::Disabled);
   CHECK(DecodeAOMode(false, true) == AOMode::Dynamic);
   CHECK(DecodeAOMode(true, true) == AOMode::Baked);
   for (const AOMode mode : { AOMode::Static, AOMode::Disabled, AOMode::Dynamic, AOMode::Baked })
   {
      bool disabled = false;
      bool dynamic = false;
      EncodeAOMode(mode, disabled, dynamic);
      CHECK(DecodeAOMode(disabled, dynamic) == mode);
   }
}

TEST_CASE("Bake environment visibility kernel")
{
   SUBCASE("open hemisphere is fully visible")
   {
      BakeScene scene;
      BakeBvh bvh(scene.vertices, scene.indices);
      uint32_t rays = 0;
      const float ao = BakeEnvironmentAO::SampleAO(scene, bvh, 0.f, 0.f, 0.f, 0.f, 0.f, 1.f, 64, 123, 0.5f, 2000.f, false, &rays);
      CHECK(rays == 64);
      CHECK(ao == doctest::Approx(1.0f));
   }

   SUBCASE("opaque and translucent overhead cards have ordered visibility")
   {
      BakeScene opaqueScene = MakeCardScene(1.f, false);
      BakeBvh opaqueBvh(opaqueScene.vertices, opaqueScene.indices);
      const float opaqueAO = BakeEnvironmentAO::SampleAO(opaqueScene, opaqueBvh, 0.f, 0.f, 0.f, 0.f, 0.f, 1.f, 64, 123, 0.5f, 2000.f, false);
      CHECK(opaqueAO < 0.75f);
      CHECK(opaqueAO >= 0.f);

      BakeScene translucentScene = MakeCardScene(0.25f, true);
      BakeBvh translucentBvh(translucentScene.vertices, translucentScene.indices);
      bool translucentHit = false;
      const float translucentAO = BakeEnvironmentAO::SampleAO(translucentScene, translucentBvh, 0.f, 0.f, 0.f, 0.f, 0.f, 1.f, 64, 123, 0.5f, 2000.f, false, nullptr, &translucentHit);
      CHECK(translucentHit);
      CHECK(translucentAO > opaqueAO + 0.02f);
      CHECK(translucentAO < 1.f);
   }

   SUBCASE("repeated translucent crossings attenuate in order")
   {
      BakeScene oneCard = MakeCardScene(0.5f, true, 1);
      BakeScene twoCards = MakeCardScene(0.5f, true, 2);
      BakeBvh oneBvh(oneCard.vertices, oneCard.indices);
      BakeBvh twoBvh(twoCards.vertices, twoCards.indices);
      const float oneAO = BakeEnvironmentAO::SampleAO(oneCard, oneBvh, 0.f, 0.f, 0.f, 0.f, 0.f, 1.f, 64, 55, 0.5f, 2000.f, false);
      const float twoAO = BakeEnvironmentAO::SampleAO(twoCards, twoBvh, 0.f, 0.f, 0.f, 0.f, 0.f, 1.f, 64, 55, 0.5f, 2000.f, false);
      CHECK(twoAO < oneAO);
   }

   SUBCASE("deterministic integration converges toward stochastic reference")
   {
      BakeScene scene = MakeCardScene(0.35f, true);
      BakeBvh bvh(scene.vertices, scene.indices);
      const float deterministic = BakeEnvironmentAO::SampleAO(scene, bvh, 0.f, 0.f, 0.f, 0.f, 0.f, 1.f, 64, 321, 0.5f, 2000.f, false);
      double stochasticMean = 0.0;
      for (uint32_t seed = 1; seed <= 4; seed++)
         stochasticMean += BakeEnvironmentAO::SampleAO(scene, bvh, 0.f, 0.f, 0.f, 0.f, 0.f, 1.f, 512, seed * 7919, 0.5f, 2000.f, true);
      stochasticMean *= 0.25;
      CHECK(fabs(deterministic - static_cast<float>(stochasticMean)) < 0.05f);
   }

   SUBCASE("deterministic chunks compose the complete sequence")
   {
      BakeScene scene = MakeCardScene(0.4f, true);
      BakeBvh bvh(scene.vertices, scene.indices);
      double accumulated = 0.0;
      for (uint32_t chunk = 0; chunk < 8; chunk++)
         accumulated += BakeEnvironmentAO::SampleAOChunk(scene, bvh, 0.f, 0.f, 0.f, 0.f, 0.f, 1.f, 64, chunk * 8, 8, 77, 0.5f, 2000.f);
      const float chunked = static_cast<float>(accumulated * (1.0 / 8.0));
      const float full = BakeEnvironmentAO::SampleAO(scene, bvh, 0.f, 0.f, 0.f, 0.f, 0.f, 1.f, 64, 77, 0.5f, 2000.f, false);
      CHECK(chunked == doctest::Approx(full).epsilon(1e-6));
   }
}

TEST_CASE("Bake UV atlas and receiver rasterization")
{
   BakeScene scene = MakeGroundScene();
   BakeUvOptions uvOptions;
   uvOptions.texelsPerUnit = 1.f;
   uvOptions.padding = 2;
   const BakeUvLayout uv = BakeUV::Generate(scene, uvOptions);
   REQUIRE(uv.success);
   CHECK(uv.width > 0);
   CHECK(uv.height > 0);
   CHECK(uv.width <= 64);
   CHECK(uv.height <= 64);
   CHECK(uv.meshes.size() == 1);
   CHECK(uv.meshes[0].stableKey == scene.parts[0].stableKey);
   CHECK(uv.utilization > 0.05f);
   for (const BakeUvVertex &v : uv.vertices)
   {
      CHECK(v.u >= 0.f);
      CHECK(v.v >= 0.f);
      CHECK(v.u <= static_cast<float>(uv.width));
      CHECK(v.v <= static_cast<float>(uv.height));
   }

   const BakeReceiverSurface surface = BakeSurface::RasterizeReceivers(uv);
   REQUIRE(surface.success);
   size_t covered = 0;
   for (const uint8_t c : surface.coverage)
      covered += c != 0 ? 1 : 0;
   CHECK(covered > 0);

   // Chart packing is allowed to touch the atlas border, so exercise dilation on a small
   // synthetic island where the expected gutter texels are unambiguous.
   constexpr uint32_t dilateWidth = 8;
   constexpr uint32_t dilateHeight = 8;
   vector<uint8_t> valid(dilateWidth * dilateHeight, 0);
   valid[3 + 3 * dilateWidth] = 1;
   vector<uint8_t> ao(valid.size(), 0);
   ao[3 + 3 * dilateWidth] = 200;
   BakeSurface::DilateR8(ao, valid, dilateWidth, dilateHeight, 2);
   size_t filled = 0;
   for (const uint8_t v : ao)
      filled += v != 0 ? 1 : 0;
   CHECK(filled > 1);
   CHECK(ao[3 + 3 * dilateWidth] == 200);
   CHECK(ao[1 + 1 * dilateWidth] == 200);
   CHECK(ao[5 + 5 * dilateWidth] == 200);
}

TEST_CASE("Bake environment full bake does not self occlude an open receiver")
{
   const BakeScene scene = MakeGroundScene();
   BakeUvOptions uvOptions;
   uvOptions.texelsPerUnit = 1.f;
   uvOptions.padding = 2;
   const BakeUvLayout uv = BakeUV::Generate(scene, uvOptions);
   REQUIRE(uv.success);

   BakeEnvironmentAOOptions options;
   options.hemisphereSamples = 16;
   options.threadCount = 1;
   options.dilationTexels = 0;
   const BakeEnvironmentAOBake bake = BakeEnvironmentAO::Bake(scene, uv, options);
   REQUIRE(bake.success);
   CHECK(bake.stats.receiverTexels > 0);
   CHECK(bake.stats.meanAO == doctest::Approx(1.0).epsilon(0.01));
   CHECK(bake.stats.minAO > 0.95f);
}

TEST_CASE("Bake scene extraction")
{
   PinTable *const table = CreateTestTable();
   Primitive *const prim = Primitive::COMCreate();
   prim->Init(0.f, 0.f, false);
   prim->SetName("BakePrimitive");
   prim->m_d.m_staticRendering = true;
   prim->m_d.m_visible = true;
   prim->m_d.m_vSize = Vertex3Ds(1.f, 1.f, 1.f);
   prim->m_mesh.m_vertices.clear();
   prim->m_mesh.m_indices.clear();
   prim->m_mesh.m_vertices.push_back({ -5.f, -5.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f });
   prim->m_mesh.m_vertices.push_back({ 5.f, -5.f, 0.f, 0.f, 0.f, 1.f, 1.f, 0.f });
   prim->m_mesh.m_vertices.push_back({ 5.f, 5.f, 0.f, 0.f, 0.f, 1.f, 1.f, 1.f });
   prim->m_mesh.m_vertices.push_back({ -5.f, 5.f, 0.f, 0.f, 0.f, 1.f, 0.f, 1.f });
   prim->m_mesh.m_indices.insert(prim->m_mesh.m_indices.end(), { 0, 1, 2, 0, 2, 3 });
   table->AddPart(prim);
   prim->Release();

   const std::unique_ptr<BakeScene> scene = BakeScene::Extract(table);
   REQUIRE(scene != nullptr);
   CHECK(scene->stats.vertexCount >= 4);
   CHECK(scene->stats.triangleCount >= 2);
   CHECK(scene->stats.receiverTriangleCount >= 2);
   CHECK(scene->stats.occluderTriangleCount >= 2);
   CHECK(!scene->parts.empty());
   CHECK(scene->parts[0].receiver);
   CHECK(scene->parts[0].occluder);

   prim->m_d.m_alpha = 25.f;
   const std::unique_ptr<BakeScene> translucentScene = BakeScene::Extract(table);
   REQUIRE(translucentScene != nullptr);
   REQUIRE(translucentScene->parts.size() == 1);
   const int materialIndex = translucentScene->parts[0].materialIndex;
   REQUIRE(materialIndex >= 0);
   CHECK(translucentScene->materials[materialIndex].opacityActive);
   CHECK(translucentScene->materials[materialIndex].opacity == doctest::Approx(0.25f));

   prim->m_d.m_addBlend = true;
   const std::unique_ptr<BakeScene> additiveScene = BakeScene::Extract(table);
   REQUIRE(additiveScene != nullptr);
   CHECK(additiveScene->parts.empty());

   table->Release();
}


TEST_CASE("Bake surface extraction uses only the raised top copy")
{
   PinTable *const table = CreateTestTable();
   Surface *const surface = Surface::COMCreate();
   surface->Init(0.f, 0.f, false);
   surface->SetName("BakeSurface");
   surface->m_curve.ClearPoints();
   surface->m_curve.PushPoint(std::make_unique<DragPoint>(&surface->m_curve, 0.f, 0.f, 0.f, false));
   surface->m_curve.PushPoint(std::make_unique<DragPoint>(&surface->m_curve, 10.f, 0.f, 0.f, false));
   surface->m_curve.PushPoint(std::make_unique<DragPoint>(&surface->m_curve, 10.f, 10.f, 0.f, false));
   surface->m_curve.PushPoint(std::make_unique<DragPoint>(&surface->m_curve, 0.f, 10.f, 0.f, false));
   surface->m_d.m_heightbottom = 5.f;
   surface->m_d.m_heighttop = 55.f;
   surface->m_d.m_topBottomVisible = true;
   surface->m_d.m_sideVisible = false;
   surface->m_d.m_visible = true;
   table->AddPart(surface);
   surface->Release();

   const std::unique_ptr<BakeScene> scene = BakeScene::Extract(table);
   REQUIRE(scene != nullptr);
   REQUIRE(scene->parts.size() == 1);
   const BakeScene::PartSpan &span = scene->parts[0];
   CHECK(span.vertexCount == 4);
   CHECK(span.indexCount == 6);
   for (uint32_t i = span.firstVertex; i < span.firstVertex + span.vertexCount; i++)
      CHECK(scene->vertices[i].z == doctest::Approx(55.f));

   table->Release();
}
