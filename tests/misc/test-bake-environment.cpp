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

void AppendVerticalWall(BakeScene &scene, const float x)
{
   BakeScene::MaterialData material;
   material.opacity = 1.f;
   material.opacityActive = false;
   const int materialIndex = static_cast<int>(scene.materials.size());
   scene.materials.push_back(material);

   BakeScene::PartSpan part;
   part.name = "VerticalWall";
   part.type = eItemPrimitive;
   part.stableKey = static_cast<uint32_t>(scene.parts.size() + 1);
   part.materialIndex = materialIndex;
   part.receiver = false;
   part.occluder = true;
   part.firstVertex = static_cast<uint32_t>(scene.vertices.size());
   part.vertexCount = 4;
   part.firstIndex = static_cast<uint32_t>(scene.indices.size());
   part.indexCount = 6;

   const uint32_t base = static_cast<uint32_t>(scene.vertices.size());
   scene.vertices.push_back({ x, -100.f, 0.f, -1.f, 0.f, 0.f, 0.f, 0.f });
   scene.vertices.push_back({ x, 100.f, 0.f, -1.f, 0.f, 0.f, 1.f, 0.f });
   scene.vertices.push_back({ x, 100.f, 100.f, -1.f, 0.f, 0.f, 1.f, 1.f });
   scene.vertices.push_back({ x, -100.f, 100.f, -1.f, 0.f, 0.f, 0.f, 1.f });
   scene.indices.insert(scene.indices.end(), { base, base + 1, base + 2, base, base + 2, base + 3 });
   const uint32_t partIndex = static_cast<uint32_t>(scene.parts.size());
   scene.triPartIndex.insert(scene.triPartIndex.end(), { partIndex, partIndex });
   scene.parts.push_back(part);
}

void AppendHorizontalFloor(BakeScene &scene, const float z)
{
   BakeScene::MaterialData material;
   material.opacity = 1.f;
   material.opacityActive = false;
   const int materialIndex = static_cast<int>(scene.materials.size());
   scene.materials.push_back(material);

   BakeScene::PartSpan part;
   part.name = "HorizontalFloor";
   part.type = eItemPrimitive;
   part.stableKey = static_cast<uint32_t>(scene.parts.size() + 1);
   part.materialIndex = materialIndex;
   part.receiver = false;
   part.occluder = true;
   part.firstVertex = static_cast<uint32_t>(scene.vertices.size());
   part.vertexCount = 4;
   part.firstIndex = static_cast<uint32_t>(scene.indices.size());
   part.indexCount = 6;

   const uint32_t base = static_cast<uint32_t>(scene.vertices.size());
   scene.vertices.push_back({ -100.f, -100.f, z, 0.f, 0.f, 1.f, 0.f, 0.f });
   scene.vertices.push_back({ 100.f, -100.f, z, 0.f, 0.f, 1.f, 1.f, 0.f });
   scene.vertices.push_back({ 100.f, 100.f, z, 0.f, 0.f, 1.f, 1.f, 1.f });
   scene.vertices.push_back({ -100.f, 100.f, z, 0.f, 0.f, 1.f, 0.f, 1.f });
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
      const BakeAOSample sample = BakeEnvironmentAO::SampleAOAndBentNormal(scene, bvh, 0.f, 0.f, 0.f, 0.f, 0.f, 1.f, 64, 123, 0.5f, 2000.f, false, &rays);
      CHECK(rays == 64);
      CHECK(sample.visibility == doctest::Approx(1.0f));
      CHECK(sample.bentX == doctest::Approx(0.0f).epsilon(0.02));
      CHECK(sample.bentY == doctest::Approx(0.0f).epsilon(0.02));
      CHECK(sample.bentZ > 0.4f);
   }

   SUBCASE("lateral occlusion bends the normal away from the occluder")
   {
      BakeScene scene;
      AppendVerticalWall(scene, 20.f);
      BakeBvh bvh(scene.vertices, scene.indices);
      const BakeAOSample sample = BakeEnvironmentAO::SampleAOAndBentNormal(scene, bvh, 0.f, 0.f, 0.f, 0.f, 0.f, 1.f, 128, 123, 0.5f, 2000.f, false);
      CHECK(sample.visibility < 0.95f);
      CHECK(sample.bentX < -0.01f);
      CHECK(sample.bentZ > 0.2f);
   }

   SUBCASE("contact floor occludes the downward half of a vertical wall hemisphere")
   {
      BakeScene scene;
      AppendHorizontalFloor(scene, 0.f);
      AppendVerticalWall(scene, 0.f);
      BakeBvh bvh(scene.vertices, scene.indices);
      const BakeAOSample sample = BakeEnvironmentAO::SampleAOAndBentNormal(scene, bvh, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 64, 123, 0.5f, 2000.f, false);
      CHECK(sample.visibility > 0.25f);
      CHECK(sample.visibility < 0.65f);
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
      double accumulatedBentX = 0.0;
      double accumulatedBentY = 0.0;
      double accumulatedBentZ = 0.0;
      uint32_t accumulatedRays = 0;
      for (uint32_t chunk = 0; chunk < 8; chunk++)
      {
         uint32_t chunkRays = 0;
         const BakeAOSample chunkSample = BakeEnvironmentAO::SampleAOAndBentNormalChunk(scene, bvh, 0.f, 0.f, 0.f, 0.f, 0.f, 1.f, 64, chunk * 8, 8, 77, 0.5f, 2000.f, &chunkRays);
         accumulated += chunkSample.visibility;
         accumulatedBentX += static_cast<double>(chunkSample.bentX) * chunkRays;
         accumulatedBentY += static_cast<double>(chunkSample.bentY) * chunkRays;
         accumulatedBentZ += static_cast<double>(chunkSample.bentZ) * chunkRays;
         accumulatedRays += chunkRays;
      }
      const float chunked = static_cast<float>(accumulated * (1.0 / 8.0));
      const BakeAOSample fullSample = BakeEnvironmentAO::SampleAOAndBentNormal(scene, bvh, 0.f, 0.f, 0.f, 0.f, 0.f, 1.f, 64, 77, 0.5f, 2000.f, false);
      CHECK(chunked == doctest::Approx(fullSample.visibility).epsilon(1e-6));
      REQUIRE(accumulatedRays == 64);
      CHECK(accumulatedBentX / accumulatedRays == doctest::Approx(fullSample.bentX).epsilon(1e-5));
      CHECK(accumulatedBentY / accumulatedRays == doctest::Approx(fullSample.bentY).epsilon(1e-5));
      CHECK(accumulatedBentZ / accumulatedRays == doctest::Approx(fullSample.bentZ).epsilon(1e-5));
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
   vector<uint8_t> validRGBA = valid;
   vector<uint8_t> rgba(validRGBA.size() * 4, 0);
   rgba[(3 + 3 * dilateWidth) * 4 + 0] = 10;
   rgba[(3 + 3 * dilateWidth) * 4 + 1] = 20;
   rgba[(3 + 3 * dilateWidth) * 4 + 2] = 30;
   rgba[(3 + 3 * dilateWidth) * 4 + 3] = 40;
   BakeSurface::DilateRGBA(rgba, validRGBA, dilateWidth, dilateHeight, 2);
   const size_t dilated = (1 + 1 * dilateWidth) * 4;
   CHECK(rgba[dilated + 0] == 10);
   CHECK(rgba[dilated + 1] == 20);
   CHECK(rgba[dilated + 2] == 30);
   CHECK(rgba[dilated + 3] == 40);
}

TEST_CASE("Bake receiver rasterization covers thin triangles conservatively")
{
   BakeUvLayout uv;
   uv.success = true;
   uv.width = 8;
   uv.height = 8;
   uv.chartCount = 1;

   auto addVertex = [&uv](const float x, const float y, const float z, const float u, const float v)
   {
      BakeUvVertex vertex;
      vertex.x = x;
      vertex.y = y;
      vertex.z = z;
      vertex.nx = 0.f;
      vertex.ny = 0.f;
      vertex.nz = 1.f;
      vertex.u = u;
      vertex.v = v;
      vertex.chartIndex = 0;
      uv.vertices.push_back(vertex);
   };
   addVertex(1.2f, 1.10f, 0.f, 1.2f, 1.10f);
   addVertex(6.8f, 1.10f, 0.f, 6.8f, 1.10f);
   addVertex(6.8f, 1.35f, 0.f, 6.8f, 1.35f);
   addVertex(1.2f, 1.35f, 0.f, 1.2f, 1.35f);
   uv.indices = { 0, 1, 2, 0, 2, 3 };
   uv.triMeshIndex = { 0, 0 };
   uv.triSourceTriangle = { 0, 1 };
   uv.triScenePartIndex = { 0, 0 };
   BakeUvMesh mesh;
   mesh.vertexCount = 4;
   mesh.indexCount = 6;
   mesh.chartCount = 1;
   uv.meshes.push_back(mesh);

   const BakeReceiverSurface surface = BakeSurface::RasterizeReceivers(uv);
   REQUIRE(surface.success);
   for (int x = 1; x <= 6; x++)
      CHECK(surface.coverage[x + 1 * uv.width] == 1);
   CHECK(surface.coverage[0 + 1 * uv.width] == 0);
   CHECK(surface.coverage[7 + 1 * uv.width] == 0);
   CHECK(surface.coverage[4 + 0 * uv.width] == 0);
   CHECK(surface.coverage[4 + 2 * uv.width] == 0);
   CHECK(surface.texels[4 + 1 * uv.width].x == doctest::Approx(4.5).epsilon(1e-5));
   CHECK(surface.texels[4 + 1 * uv.width].y == doctest::Approx(1.35).epsilon(1e-5));
   CHECK(surface.texels[4 + 1 * uv.width].nz == doctest::Approx(1.0).epsilon(1e-6));
}

TEST_CASE("Bake conservative edge texels receive adjacent wall occlusion")
{
   BakeScene scene;
   BakeScene::PartSpan strip;
   strip.name = "ThinStrip";
   strip.type = eItemPrimitive;
   strip.stableKey = 1;
   strip.receiver = true;
   strip.occluder = false;
   strip.firstVertex = 0;
   strip.vertexCount = 4;
   strip.firstIndex = 0;
   strip.indexCount = 6;
   scene.vertices.push_back({ 0.f, -10.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f });
   scene.vertices.push_back({ 2.f, -10.f, 0.f, 0.f, 0.f, 1.f, 1.f, 0.f });
   scene.vertices.push_back({ 2.f, 10.f, 0.f, 0.f, 0.f, 1.f, 1.f, 1.f });
   scene.vertices.push_back({ 0.f, 10.f, 0.f, 0.f, 0.f, 1.f, 0.f, 1.f });
   scene.indices.insert(scene.indices.end(), { 0, 1, 2, 0, 2, 3 });
   scene.triPartIndex.insert(scene.triPartIndex.end(), { 0, 0 });
   scene.parts.push_back(strip);
   AppendVerticalWall(scene, 0.f);

   BakeUvLayout uv;
   uv.success = true;
   uv.width = 8;
   uv.height = 24;
   uv.chartCount = 1;
   uv.vertices.push_back({ 0.f, -10.f, 0.f, 0.f, 0.f, 1.f, 1.1f, 2.f, 0, 0 });
   uv.vertices.push_back({ 2.f, -10.f, 0.f, 0.f, 0.f, 1.f, 1.4f, 2.f, 1, 0 });
   uv.vertices.push_back({ 2.f, 10.f, 0.f, 0.f, 0.f, 1.f, 1.4f, 22.f, 2, 0 });
   uv.vertices.push_back({ 0.f, 10.f, 0.f, 0.f, 0.f, 1.f, 1.1f, 22.f, 3, 0 });
   uv.indices = { 0, 1, 2, 0, 2, 3 };
   uv.triMeshIndex = { 0, 0 };
   uv.triSourceTriangle = { 0, 1 };
   uv.triScenePartIndex = { 0, 0 };

   BakeEnvironmentAOOptions options;
   options.hemisphereSamples = 32;
   options.threadCount = 1;
   options.dilationTexels = 0;
   const BakeEnvironmentAOBake bake = BakeEnvironmentAO::Bake(scene, uv, options);
   REQUIRE(bake.success);
   REQUIRE(bake.stats.receiverTexels > 0);
   CHECK(bake.stats.meanAO < 0.75);
   CHECK(bake.stats.maxAO < 0.95f);
}

TEST_CASE("Bake data encoding normalizes bent normals")
{
   uint8_t encoded[4] = {};
   BakeSurface::EncodeBakeDataRGBA(encoded, 0.25f, 0.f, 0.f, 2.f, 1.f, 0.f, 0.f);
   CHECK(encoded[0] == 128);
   CHECK(encoded[1] == 128);
   CHECK(encoded[2] == 255);
   CHECK(encoded[3] == 64);

   BakeSurface::EncodeBakeDataRGBA(encoded, 1.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f);
   CHECK(encoded[0] == 255);
   CHECK(encoded[1] == 128);
   CHECK(encoded[2] == 128);
   CHECK(encoded[3] == 255);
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
   REQUIRE(bake.bakeData.size() == bake.surface.coverage.size() * 4);
   double meanBentZ = 0.0;
   size_t coveredTexels = 0;
   for (size_t pixel = 0; pixel < bake.surface.coverage.size(); pixel++)
   {
      if (bake.surface.coverage[pixel] == 0)
         continue;
      meanBentZ += static_cast<double>(bake.bakeData[pixel * 4 + 2]) * (2.0 / 255.0) - 1.0;
      coveredTexels++;
   }
   REQUIRE(coveredTexels > 0);
   CHECK(meanBentZ / static_cast<double>(coveredTexels) > 0.95);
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

   // Bake-aware render mesh copies are built from the render-space twin vertices: they must be
   // 1:1 with the playfield-space scene vertices (xatlas sourceVertex indices address both).
   CHECK(scene->renderVertices.size() == scene->vertices.size());
   const BakeScene::PartSpan &primSpan = scene->parts[0];
   REQUIRE(primSpan.vertexCount >= 4);
   // The test primitive sits at the origin with unit size and no rotation: identity object
   // transform, so the twin matches the authored mesh coordinates exactly.
   CHECK(scene->renderVertices[primSpan.firstVertex].x == doctest::Approx(-5.f));
   CHECK(scene->renderVertices[primSpan.firstVertex].y == doctest::Approx(-5.f));
   CHECK(scene->renderVertices[primSpan.firstVertex].z == doctest::Approx(0.f));
   CHECK(scene->partInvSpaceTransforms.size() > primSpan.stableKey);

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
   CHECK(span.submeshOrdinal == 0); // top face ordinal, matched by the render binding
   CHECK(scene->renderVertices.size() == scene->vertices.size());
   for (uint32_t i = span.firstVertex; i < span.firstVertex + span.vertexCount; i++)
   {
      CHECK(scene->vertices[i].z == doctest::Approx(55.f));
      CHECK(scene->renderVertices[i].z == doctest::Approx(55.f));
   }

   table->Release();
}
