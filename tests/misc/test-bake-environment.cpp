// license:GPLv3+

#include "core/stdafx.h"
#include "../vpx-test.h"

#include "bake/BakeDirectLighting.h"
#include "bake/BakeEnvironmentAO.h"
#include "bake/BakeGpuScene.h"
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

BakeScene::LightEntry MakeTestLight(const float x, const float y, const float z, const float intensity = 1.f, const float radius = 0.f)
{
   BakeScene::LightEntry light;
   light.posX = x;
   light.posY = y;
   light.posZ = z;
   light.colorR = 1.f;
   light.colorG = 1.f;
   light.colorB = 1.f;
   light.intensity = intensity;
   light.falloff = 100.f;
   light.emitterRadius = radius;
   return light;
}

BakeReceiverTexel MakeGroundTexel()
{
   BakeReceiverTexel texel;
   texel.x = 0.f;
   texel.y = 0.f;
   texel.z = 0.f;
   texel.nx = 0.f;
   texel.ny = 0.f;
   texel.nz = 1.f;
   texel.partIndex = 0;
   texel.chartIndex = 0;
   return texel;
}


size_t PackedVis(const uint32_t x, const uint32_t y, const uint32_t width, const uint32_t slot, const uint32_t channel)
{
   return BakeDirectLighting::PackedVisibilityOffset(x, y, width, slot, channel);
}

int AddConstantTexture(BakeScene &scene, const uint8_t r, const uint8_t g, const uint8_t b, const uint8_t a)
{
   std::shared_ptr<BaseTexture> bitmap = BaseTexture::Create(1, 1, BaseTexture::RGBA);
   uint8_t *data = static_cast<uint8_t *>(bitmap->data());
   data[0] = r;
   data[1] = g;
   data[2] = b;
   data[3] = a;
   BakeScene::TextureData texture;
   texture.bitmap = bitmap;
   texture.linearColor = true;
   scene.textures.push_back(texture);
   return static_cast<int>(scene.textures.size()) - 1;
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

TEST_CASE("Bake direct light visibility kernel")
{
   SUBCASE("an open point light is fully visible but not baked")
   {
      BakeScene scene = MakeGroundScene();
      scene.lights.push_back(MakeTestLight(0.f, 0.f, 20.f));
      BakeBvh bvh(scene.vertices, scene.indices);
      const BakeDirectLighting::TexelResult result = BakeDirectLighting::BakeTexel(scene, bvh, MakeGroundTexel(), 123, 0.5f);
      CHECK(result.lightIds[0] == 0);
      CHECK(result.rays == 1);
      CHECK(result.influencingLightCount == 1);
      CHECK(result.evaluatedLightCount == 1);
      CHECK(result.unevaluatedLightCount == 0);
      CHECK(result.unoccludedLightCount == 1);
   }

   SUBCASE("opaque and translucent blockers attenuate a point light in order")
   {
      BakeScene opaqueScene = MakeGroundScene();
      AppendHorizontalFloor(opaqueScene, 10.f);
      opaqueScene.lights.push_back(MakeTestLight(0.f, 0.f, 20.f));
      BakeBvh opaqueBvh(opaqueScene.vertices, opaqueScene.indices);
      const BakeDirectLighting::TexelResult opaque = BakeDirectLighting::BakeTexel(opaqueScene, opaqueBvh, MakeGroundTexel(), 123, 0.5f);
      CHECK(opaque.visibility[0] < 5);

      BakeScene translucentScene = MakeGroundScene();
      AppendHorizontalFloor(translucentScene, 10.f);
      const int materialIndex = translucentScene.parts.back().materialIndex;
      REQUIRE(materialIndex >= 0);
      translucentScene.materials[materialIndex].opacity = 0.25f;
      translucentScene.materials[materialIndex].opacityActive = true;
      translucentScene.lights.push_back(MakeTestLight(0.f, 0.f, 20.f));
      BakeBvh translucentBvh(translucentScene.vertices, translucentScene.indices);
      const BakeDirectLighting::TexelResult translucent = BakeDirectLighting::BakeTexel(translucentScene, translucentBvh, MakeGroundTexel(), 123, 0.5f);
      CHECK(translucent.visibility[0] > opaque.visibility[0] + 100);
      CHECK(translucent.visibility[0] < 230);
   }

   SUBCASE("a finite emitter integrates a penumbra")
   {
      BakeScene scene = MakeGroundScene();
      AppendVerticalWall(scene, 0.f);
      scene.lights.push_back(MakeTestLight(0.f, 0.f, 20.f, 1.f, 10.f));
      BakeBvh bvh(scene.vertices, scene.indices);
      BakeReceiverTexel texel = MakeGroundTexel();
      texel.x = -5.f;
      const BakeDirectLighting::TexelResult result = BakeDirectLighting::BakeTexel(scene, bvh, texel, 123, 0.5f);
      REQUIRE(result.lightIds[0] == 1);
      CHECK(result.visibility[0] > 10);
      CHECK(result.visibility[0] < 245);
   }

   SUBCASE("the four strongest overlapping occluded lights are slotted and overflow is counted")
   {
      BakeScene scene = MakeGroundScene();
      AppendHorizontalFloor(scene, 10.f);
      for (int i = 0; i < 6; i++)
         scene.lights.push_back(MakeTestLight(0.f, 0.f, 20.f, static_cast<float>(i + 1)));
      BakeBvh bvh(scene.vertices, scene.indices);
      const BakeDirectLighting::TexelResult result = BakeDirectLighting::BakeTexel(scene, bvh, MakeGroundTexel(), 123, 0.5f);
      CHECK(result.influencingLightCount == 6);
      CHECK(result.evaluatedLightCount == 4);
      CHECK(result.unevaluatedLightCount == 2);
      CHECK(result.unoccludedLightCount == 0);
      CHECK(result.lightIds[0] == 6);
      CHECK(result.lightIds[1] == 5);
      CHECK(result.lightIds[2] == 4);
      CHECK(result.lightIds[3] == 3);
   }

   SUBCASE("unoccluded stronger lights yield their slots to weaker occluded lights")
   {
      BakeScene scene = MakeGroundScene();
      AppendVerticalWall(scene, 10.f);
      for (int i = 0; i < 5; i++)
         scene.lights.push_back(MakeTestLight(-20.f, 0.f, 20.f, 10.f - static_cast<float>(i)));
      scene.lights.push_back(MakeTestLight(20.f, 0.f, 20.f, 1.f));
      BakeBvh bvh(scene.vertices, scene.indices);
      const BakeDirectLighting::TexelResult result = BakeDirectLighting::BakeTexel(scene, bvh, MakeGroundTexel(), 123, 0.5f);
      CHECK(result.influencingLightCount == 6);
      CHECK(result.evaluatedLightCount == 6);
      CHECK(result.unevaluatedLightCount == 0);
      CHECK(result.unoccludedLightCount == 5);
      CHECK(result.lightIds[0] == 6);
      CHECK(result.lightIds[1] == 0);
      CHECK(result.visibility[0] < 5);
      CHECK(result.rays == 6);
   }

   SUBCASE("candidate backfill remains bounded by the original visibility ray budget")
   {
      BakeScene scene = MakeGroundScene();
      for (int i = 0; i < 12; i++)
         scene.lights.push_back(MakeTestLight(0.f, 0.f, 20.f, 1.f, 5.f));
      BakeBvh bvh(scene.vertices, scene.indices);
      const BakeDirectLighting::TexelResult result = BakeDirectLighting::BakeTexel(scene, bvh, MakeGroundTexel(), 123, 0.5f);
      CHECK(result.influencingLightCount == 12);
      CHECK(result.evaluatedLightCount < 12);
      CHECK(result.unevaluatedLightCount == 12 - result.evaluatedLightCount);
      CHECK(result.rays <= BakeDirectLighting::kMaxVisibilityRaysPerTexel);
      CHECK(result.lightIds[0] == 0);
   }

   SUBCASE("back-side light rays do not self-shadow the receiver")
   {
      BakeScene scene = MakeGroundScene();
      AppendHorizontalFloor(scene, -10.f);
      const int materialIndex = scene.parts.back().materialIndex;
      REQUIRE(materialIndex >= 0);
      scene.materials[materialIndex].opacity = 0.25f;
      scene.materials[materialIndex].opacityActive = true;
      scene.lights.push_back(MakeTestLight(0.f, 0.f, -20.f));
      BakeBvh bvh(scene.vertices, scene.indices);
      const BakeDirectLighting::TexelResult result = BakeDirectLighting::BakeTexel(scene, bvh, MakeGroundTexel(), 123, 0.5f);
      REQUIRE(result.lightIds[0] == 1);
      CHECK(result.visibility[0] > 170);
      CHECK(result.visibility[0] < 210);
      CHECK(result.unoccludedLightCount == 0);
   }

   SUBCASE("transmissive red plastic produces a red spectral shadow")
   {
      BakeScene scene = MakeGroundScene();
      AppendHorizontalFloor(scene, 10.f);
      const int materialIndex = scene.parts.back().materialIndex;
      REQUIRE(materialIndex >= 0);
      scene.materials[materialIndex].transmission = 0.5f;
      scene.materials[materialIndex].baseR = 1.f;
      scene.materials[materialIndex].baseG = 0.f;
      scene.materials[materialIndex].baseB = 0.f;
      scene.lights.push_back(MakeTestLight(0.f, 0.f, 20.f));
      BakeBvh bvh(scene.vertices, scene.indices);
      const BakeDirectLighting::TexelResult result = BakeDirectLighting::BakeTexel(scene, bvh, MakeGroundTexel(), 123, 0.5f);
      REQUIRE(result.lightIds[0] == 1);
      CHECK(result.visibility[0] > 110);
      CHECK(result.visibility[0] < 145);
      CHECK(result.visibility[1] < 5);
      CHECK(result.visibility[2] < 5);
   }

   SUBCASE("alpha holes transmit white and are not baked")
   {
      BakeScene scene = MakeGroundScene();
      AppendHorizontalFloor(scene, 10.f);
      const int materialIndex = scene.parts.back().materialIndex;
      REQUIRE(materialIndex >= 0);
      scene.materials[materialIndex].transmission = 0.75f;
      scene.parts.back().baseTextureIndex = AddConstantTexture(scene, 255, 0, 0, 0);
      scene.lights.push_back(MakeTestLight(0.f, 0.f, 20.f));
      BakeBvh bvh(scene.vertices, scene.indices);
      const BakeDirectLighting::TexelResult result = BakeDirectLighting::BakeTexel(scene, bvh, MakeGroundTexel(), 123, 0.5f);
      CHECK(result.lightIds[0] == 0);
      CHECK(result.evaluatedLightCount == 1);
      CHECK(result.unoccludedLightCount == 1);
   }

   SUBCASE("the ORM alpha mask disables thin-sheet transmission")
   {
      BakeScene scene = MakeGroundScene();
      AppendHorizontalFloor(scene, 10.f);
      const int materialIndex = scene.parts.back().materialIndex;
      REQUIRE(materialIndex >= 0);
      scene.materials[materialIndex].transmission = 1.f;
      scene.materials[materialIndex].baseR = 1.f;
      scene.materials[materialIndex].baseG = 0.f;
      scene.materials[materialIndex].baseB = 0.f;
      scene.parts.back().ormTextureIndex = AddConstantTexture(scene, 255, 255, 255, 0);
      scene.lights.push_back(MakeTestLight(0.f, 0.f, 20.f));
      BakeBvh bvh(scene.vertices, scene.indices);
      const BakeDirectLighting::TexelResult result = BakeDirectLighting::BakeTexel(scene, bvh, MakeGroundTexel(), 123, 0.5f);
      REQUIRE(result.lightIds[0] == 1);
      CHECK(result.visibility[0] < 5);
      CHECK(result.visibility[1] < 5);
      CHECK(result.visibility[2] < 5);
   }

   SUBCASE("stacked spectral plastics multiply their transmission")
   {
      BakeScene scene = MakeGroundScene();
      AppendHorizontalFloor(scene, 8.f);
      AppendHorizontalFloor(scene, 12.f);
      REQUIRE(scene.parts.size() >= 3);
      BakeScene::PartSpan &redPart = scene.parts[scene.parts.size() - 2];
      BakeScene::PartSpan &greenPart = scene.parts[scene.parts.size() - 1];
      scene.materials[redPart.materialIndex].transmission = 1.f;
      scene.materials[redPart.materialIndex].baseR = 1.f;
      scene.materials[redPart.materialIndex].baseG = 0.f;
      scene.materials[redPart.materialIndex].baseB = 0.f;
      scene.materials[greenPart.materialIndex].transmission = 1.f;
      scene.materials[greenPart.materialIndex].baseR = 0.f;
      scene.materials[greenPart.materialIndex].baseG = 1.f;
      scene.materials[greenPart.materialIndex].baseB = 0.f;
      scene.lights.push_back(MakeTestLight(0.f, 0.f, 20.f));
      BakeBvh bvh(scene.vertices, scene.indices);
      const BakeDirectLighting::TexelResult result = BakeDirectLighting::BakeTexel(scene, bvh, MakeGroundTexel(), 123, 0.5f);
      REQUIRE(result.lightIds[0] == 1);
      CHECK(result.visibility[0] < 5);
      CHECK(result.visibility[1] < 5);
      CHECK(result.visibility[2] < 5);
   }

   SUBCASE("translucent sheet without transmission tints its passthrough")
   {
      // A red translucent plastic (opacity-blended, no thin-sheet transmission authoring) is a
      // continuous sheet: the light it passes is filtered by its colors, not white cutout holes.
      BakeScene scene;
      AppendHorizontalFloor(scene, 10.f);
      const int materialIndex = scene.parts.back().materialIndex;
      REQUIRE(materialIndex >= 0);
      scene.materials[materialIndex].opacityActive = true;
      scene.materials[materialIndex].opacity = 0.5f;
      scene.materials[materialIndex].baseR = 1.f;
      scene.materials[materialIndex].baseG = 0.f;
      scene.materials[materialIndex].baseB = 0.f;
      BakeBvh bvh(scene.vertices, scene.indices);
      const BakeSpectrum transmission = BakeEnvironmentAO::ShadowSpectralTransmittance(scene, bvh, Vertex3Ds(0.f, 0.f, 0.f), Vertex3Ds(0.f, 0.f, 1.f), 20.f);
      CHECK(transmission.r == doctest::Approx(0.5f).epsilon(1e-5));
      CHECK(transmission.g == doctest::Approx(0.f).epsilon(1e-5));
      CHECK(transmission.b == doctest::Approx(0.f).epsilon(1e-5));
   }

   SUBCASE("texture alpha holes still pass light unfiltered through a translucent sheet")
   {
      BakeScene scene;
      AppendHorizontalFloor(scene, 10.f);
      const int materialIndex = scene.parts.back().materialIndex;
      REQUIRE(materialIndex >= 0);
      scene.materials[materialIndex].opacityActive = true;
      scene.materials[materialIndex].opacity = 0.5f;
      scene.materials[materialIndex].baseR = 1.f;
      scene.materials[materialIndex].baseG = 0.f;
      scene.materials[materialIndex].baseB = 0.f;
      scene.parts.back().baseTextureIndex = AddConstantTexture(scene, 255, 255, 255, 0);
      BakeBvh bvh(scene.vertices, scene.indices);
      const BakeSpectrum transmission = BakeEnvironmentAO::ShadowSpectralTransmittance(scene, bvh, Vertex3Ds(0.f, 0.f, 0.f), Vertex3Ds(0.f, 0.f, 1.f), 20.f);
      CHECK(transmission.r == doctest::Approx(1.f).epsilon(1e-5));
      CHECK(transmission.g == doctest::Approx(1.f).epsilon(1e-5));
      CHECK(transmission.b == doctest::Approx(1.f).epsilon(1e-5));
   }

   SUBCASE("scalar ambient occlusion passes through a transmissive sheet")
   {
      // Ambient occlusion uses the achromatic passed fraction: an opaque but transmissive sheet
      // (clear plastic) barely shadows ambient light instead of blocking it like a solid wall.
      BakeScene scene;
      AppendHorizontalFloor(scene, 10.f);
      const int materialIndex = scene.parts.back().materialIndex;
      REQUIRE(materialIndex >= 0);
      scene.materials[materialIndex].transmission = 0.5f;
      BakeBvh bvh(scene.vertices, scene.indices);
      const float transmittance = BakeEnvironmentAO::ShadowTransmittance(scene, bvh, Vertex3Ds(0.f, 0.f, 0.f), Vertex3Ds(0.f, 0.f, 1.f), 20.f);
      CHECK(transmittance == doctest::Approx(0.5f).epsilon(1e-4));
   }

   SUBCASE("scalar ambient occlusion is unchanged for a sheet without transmission")
   {
      BakeScene scene;
      AppendHorizontalFloor(scene, 10.f);
      BakeBvh bvh(scene.vertices, scene.indices);
      const float transmittance = BakeEnvironmentAO::ShadowTransmittance(scene, bvh, Vertex3Ds(0.f, 0.f, 0.f), Vertex3Ds(0.f, 0.f, 1.f), 20.f);
      CHECK(transmittance == doctest::Approx(0.f).epsilon(1e-4));
   }

   SUBCASE("transmissive receiver texel filters its backside lighting")
   {
      // Light reaching the back face of a transmissive sheet is filtered by the sheet at the
      // texel itself (the sheet is infinitely thin): the physical core of backlit plastics.
      BakeScene scene;
      AppendHorizontalFloor(scene, 10.f);
      const int redIndex = scene.parts.back().materialIndex;
      scene.materials[redIndex].transmission = 0.5f;
      scene.materials[redIndex].baseR = 1.f;
      scene.materials[redIndex].baseG = 0.f;
      scene.materials[redIndex].baseB = 0.f;
      const uint32_t partIndex = static_cast<uint32_t>(scene.parts.size() - 1);
      const BakeSpectrum filter = BakeEnvironmentAO::SheetTransmissionAtTexel(scene, partIndex, 0.5f, 0.5f);
      CHECK(filter.r == doctest::Approx(0.5f).epsilon(1e-4));
      CHECK(filter.g == doctest::Approx(0.f).epsilon(1e-4));
      CHECK(filter.b == doctest::Approx(0.f).epsilon(1e-4));
   }

   SUBCASE("opaque receiver texel keeps the legacy passthrough")
   {
      BakeScene scene;
      AppendHorizontalFloor(scene, 10.f);
      const uint32_t partIndex = static_cast<uint32_t>(scene.parts.size() - 1);
      const BakeSpectrum filter = BakeEnvironmentAO::SheetTransmissionAtTexel(scene, partIndex, 0.5f, 0.5f);
      CHECK(filter.r == doctest::Approx(1.f).epsilon(1e-4));
      CHECK(filter.g == doctest::Approx(1.f).epsilon(1e-4));
      CHECK(filter.b == doctest::Approx(1.f).epsilon(1e-4));
   }

   SUBCASE("receiver crossing keeps the legacy ray-level passthrough")
   {
      // The sheet filtering happens at the texel level, so the ray-level receiver crossing
      // stays unfiltered even for transmissive receivers (no double filtering).
      BakeScene scene;
      AppendHorizontalFloor(scene, 10.f);
      const int redIndex = scene.parts.back().materialIndex;
      scene.materials[redIndex].transmission = 0.5f;
      BakeBvh bvh(scene.vertices, scene.indices);
      const uint32_t partIndex = static_cast<uint32_t>(scene.parts.size() - 1);
      const BakeSpectrum transmission = BakeEnvironmentAO::ShadowSpectralTransmittance(scene, bvh, Vertex3Ds(0.f, 0.f, 20.f), Vertex3Ds(0.f, 0.f, -1.f), 30.f, partIndex);
      CHECK(transmission.r == doctest::Approx(1.f).epsilon(1e-4));
      CHECK(transmission.g == doctest::Approx(1.f).epsilon(1e-4));
      CHECK(transmission.b == doctest::Approx(1.f).epsilon(1e-4));
   }

   SUBCASE("base texture color tints covered transmission")
   {
      BakeScene scene;
      AppendHorizontalFloor(scene, 10.f);
      const int materialIndex = scene.parts.back().materialIndex;
      REQUIRE(materialIndex >= 0);
      scene.materials[materialIndex].transmission = 0.5f;
      scene.parts.back().baseTextureIndex = AddConstantTexture(scene, 255, 0, 0, 255);
      BakeBvh bvh(scene.vertices, scene.indices);
      const BakeSpectrum transmission = BakeEnvironmentAO::ShadowSpectralTransmittance(scene, bvh, Vertex3Ds(0.f, 0.f, 0.f), Vertex3Ds(0.f, 0.f, 1.f), 20.f);
      CHECK(transmission.r == doctest::Approx(0.5f).epsilon(1e-5));
      CHECK(transmission.g == doctest::Approx(0.f).epsilon(1e-5));
      CHECK(transmission.b == doctest::Approx(0.f).epsilon(1e-5));
   }

   SUBCASE("spectral transmission is direction symmetric")
   {
      BakeScene scene;
      AppendHorizontalFloor(scene, 10.f);
      const int materialIndex = scene.parts.back().materialIndex;
      REQUIRE(materialIndex >= 0);
      scene.materials[materialIndex].transmission = 0.5f;
      scene.materials[materialIndex].baseR = 1.f;
      scene.materials[materialIndex].baseG = 0.25f;
      scene.materials[materialIndex].baseB = 0.f;
      BakeBvh bvh(scene.vertices, scene.indices);
      const BakeSpectrum up = BakeEnvironmentAO::ShadowSpectralTransmittance(scene, bvh, Vertex3Ds(0.f, 0.f, 0.f), Vertex3Ds(0.f, 0.f, 1.f), 20.f);
      const BakeSpectrum down = BakeEnvironmentAO::ShadowSpectralTransmittance(scene, bvh, Vertex3Ds(0.f, 0.f, 20.f), Vertex3Ds(0.f, 0.f, -1.f), 20.f);
      CHECK(up.r == doctest::Approx(0.5f).epsilon(1e-5));
      CHECK(up.g == doctest::Approx(0.125f).epsilon(1e-5));
      CHECK(up.b == doctest::Approx(0.f).epsilon(1e-5));
      CHECK(down.r == doctest::Approx(up.r).epsilon(1e-6));
      CHECK(down.g == doctest::Approx(up.g).epsilon(1e-6));
      CHECK(down.b == doctest::Approx(up.b).epsilon(1e-6));
   }
}

TEST_CASE("Bake direct light postprocess keeps slot records coherent")
{
   constexpr uint32_t width = 8;
   constexpr uint32_t height = 8;
   BakeReceiverSurface surface;
   surface.success = true;
   surface.width = width;
   surface.height = height;
   surface.coverage.assign(width * height, 0);
   surface.texels.resize(width * height);
   const size_t center = 3 + 3 * width;
   surface.coverage[center] = 1;
   surface.texels[center].nz = 1.f;
   for (BakeReceiverTexel &texel : surface.texels)
   {
      texel.nz = 1.f;
      texel.chartIndex = 0;
   }

   vector<uint8_t> indices(width * height * 4, 0);
   vector<uint8_t> visibility(width * height * BakeDirectLighting::kSlotCount * BakeDirectLighting::kVisibilityBytesPerSlot, 255);
   for (uint32_t slot = 0; slot < BakeDirectLighting::kSlotCount; slot++)
   {
      indices[center * 4 + slot] = static_cast<uint8_t>(slot + 1);
      for (uint32_t channel = 0; channel < BakeDirectLighting::kChannelCount; channel++)
         visibility[PackedVis(3, 3, width, slot, channel)] = static_cast<uint8_t>(10 + slot * 40 + channel * 10);
   }
   BakeDirectLighting::PostprocessLightData(indices, visibility, surface, 0, 2);
   const size_t padding = (1 + 1 * width) * 4;
   CHECK(indices[padding + 0] == 1);
   CHECK(indices[padding + 1] == 2);
   CHECK(indices[padding + 2] == 3);
   CHECK(indices[padding + 3] == 4);
   for (uint32_t slot = 0; slot < BakeDirectLighting::kSlotCount; slot++)
      for (uint32_t channel = 0; channel < BakeDirectLighting::kChannelCount; channel++)
         CHECK(visibility[PackedVis(1, 1, width, slot, channel)] == static_cast<uint8_t>(10 + slot * 40 + channel * 10));
}

TEST_CASE("Bake direct light denoise only mixes matching light slots")
{
   constexpr uint32_t width = 3;
   constexpr uint32_t height = 1;
   BakeReceiverSurface surface;
   surface.success = true;
   surface.width = width;
   surface.height = height;
   surface.coverage.assign(width * height, 1);
   surface.texels.resize(width * height);
   for (uint32_t x = 0; x < width; x++)
   {
      surface.texels[x].x = static_cast<float>(x);
      surface.texels[x].nz = 1.f;
   }

   vector<uint8_t> indices(width * height * 4, 0);
   vector<uint8_t> visibility(width * height * BakeDirectLighting::kSlotCount * BakeDirectLighting::kVisibilityBytesPerSlot, 255);
   indices[0] = 1;
   visibility[PackedVis(0, 0, width, 0, 0)] = 10;
   visibility[PackedVis(0, 0, width, 0, 1)] = 20;
   visibility[PackedVis(0, 0, width, 0, 2)] = 30;
   indices[4] = 2; // same slot, different light: must not be averaged into the center value
   visibility[PackedVis(1, 0, width, 0, 0)] = 250;
   BakeDirectLighting::PostprocessLightData(indices, visibility, surface, 1, 0);
   CHECK(visibility[PackedVis(0, 0, width, 0, 0)] == 10);
   CHECK(visibility[PackedVis(0, 0, width, 0, 1)] == 20);
   CHECK(visibility[PackedVis(0, 0, width, 0, 2)] == 30);

   indices[4] = 1;
   visibility[PackedVis(1, 0, width, 0, 0)] = 250;
   visibility[PackedVis(1, 0, width, 0, 1)] = 240;
   visibility[PackedVis(1, 0, width, 0, 2)] = 230;
   visibility[PackedVis(0, 0, width, 0, 0)] = 10;
   visibility[PackedVis(0, 0, width, 0, 1)] = 20;
   visibility[PackedVis(0, 0, width, 0, 2)] = 30;
   BakeDirectLighting::PostprocessLightData(indices, visibility, surface, 1, 0);
   CHECK(visibility[PackedVis(0, 0, width, 0, 0)] > 10);
   CHECK(visibility[PackedVis(0, 0, width, 0, 0)] < 250);
   CHECK(visibility[PackedVis(0, 0, width, 0, 1)] > 20);
   CHECK(visibility[PackedVis(0, 0, width, 0, 1)] < 240);
   CHECK(visibility[PackedVis(0, 0, width, 0, 2)] > 30);
   CHECK(visibility[PackedVis(0, 0, width, 0, 2)] < 230);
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

TEST_CASE("Bake UV generation tolerates degenerate triangles")
{
   BakeScene scene;
   BakeScene::PartSpan part;
   part.name = "DegeneratePart";
   part.type = eItemPrimitive;
   part.stableKey = 1;
   part.receiver = true;
   part.occluder = true;
   part.firstVertex = 0;
   part.vertexCount = 5;
   part.firstIndex = 0;
   part.indexCount = 9;

   // Valid quad plus a zero-area triangle sharing two of its positions (zero-length edge and
   // zero surface): xatlas must reject the face, and the bake UV pipeline must tolerate it.
   scene.vertices.push_back({ -100.f, -100.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f });
   scene.vertices.push_back({ 100.f, -100.f, 0.f, 0.f, 0.f, 1.f, 1.f, 0.f });
   scene.vertices.push_back({ 100.f, 100.f, 0.f, 0.f, 0.f, 1.f, 1.f, 1.f });
   scene.vertices.push_back({ -100.f, 100.f, 0.f, 0.f, 0.f, 1.f, 0.f, 1.f });
   scene.vertices.push_back({ -100.f, -100.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f }); // coincident with vertex 0
   scene.indices.insert(scene.indices.end(), { 0, 1, 2, 0, 2, 3, 0, 4, 1 });
   scene.triPartIndex.insert(scene.triPartIndex.end(), { 0, 0, 0 });
   scene.parts.push_back(part);

   BakeUvOptions uvOptions;
   uvOptions.texelsPerUnit = 1.f;
   uvOptions.padding = 2;
   const BakeUvLayout uv = BakeUV::Generate(scene, uvOptions);
   REQUIRE_MESSAGE(uv.success, uv.error);
   CHECK(uv.invalidVertexCount == 3);
   CHECK(uv.width > 0);
   CHECK(uv.height > 0);

   // The quad must still be charted normally and rasterize receiver texels.
   const BakeReceiverSurface surface = BakeSurface::RasterizeReceivers(uv);
   REQUIRE(surface.success);
   size_t covered = 0;
   for (const uint8_t c : surface.coverage)
      covered += c != 0 ? 1 : 0;
   CHECK(covered > 0);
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


TEST_CASE("Bake UV generation keeps the requested texel density when the atlas fits")
{
   CComObject<PinTable> *tableObj = nullptr;
   CComObject<PinTable>::CreateInstance(&tableObj);
   PinTable *const table = tableObj;
   table->AddRef();
   TestFileFeedback feedback;
   REQUIRE(SUCCEEDED(table->LoadGameFromFilename(GetAssetPath() / "test000-default-table.vpx", feedback)));
   const std::unique_ptr<BakeScene> scene = BakeScene::Extract(table);
   REQUIRE(scene != nullptr);

   BakeUvOptions uvOptions;
   uvOptions.texelsPerUnit = 0.25f;
   uvOptions.padding = 2;
   uvOptions.maxDimension = 4096;
   const BakeUvLayout uv = BakeUV::Generate(*scene, uvOptions);
   REQUIRE_MESSAGE(uv.success, uv.error);
   // Density stability: a table whose atlas fits the dimension budget must bake at the full
   // requested density, without the reduction retry kicking in.
   CHECK(uv.texelsPerUnit == doctest::Approx(0.25f));
   // Geometric charting must not fragment the way input texture UV seams did (this table
   // produced over 22000 charts when input UV islands were forced as chart boundaries).
   CHECK(uv.chartCount < 15000);
   MESSAGE("default table: density=", uv.texelsPerUnit, " charts=", uv.chartCount, " atlas=", uv.width, "x", uv.height, " util=", uv.utilization);
   table->Release();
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
   Material *const plastic = new Material();
   plastic->m_name = "BakePlastic";
   plastic->m_type = Material::MaterialType::PBR;
   plastic->m_fWrapLighting = 0.4f;
   plastic->m_cBase = RGB(255, 0, 0);
   table->AddMaterial(plastic);
   prim->m_d.m_szMaterial = plastic->m_name;
   Texture *const ormImage = table->ImportImage(GetAssetPath() / "test000-default-table-Ref.webp", "bake_orm_test"s);
   REQUIRE(ormImage != nullptr);
   prim->m_d.m_szORMMap = ormImage->GetName();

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
   REQUIRE(primSpan.materialIndex >= 0);
   CHECK(scene->materials[primSpan.materialIndex].transmission == doctest::Approx(0.4f));
   CHECK(scene->materials[primSpan.materialIndex].baseR == doctest::Approx(1.f));
   CHECK(scene->materials[primSpan.materialIndex].baseG == doctest::Approx(0.f));
   CHECK(scene->materials[primSpan.materialIndex].baseB == doctest::Approx(0.f));
   CHECK(primSpan.ormTextureIndex >= 0);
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
   CHECK(translucentScene->materials[materialIndex].transmission == doctest::Approx(0.4f));
   CHECK(translucentScene->materials[materialIndex].baseR == doctest::Approx(1.f));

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

namespace
{

// CPU mirror of the cs_bake_ao shader traversal over the packed GPU scene layout. Validates
// that the packed node/triangle/index bit layout produces the same hits as the source BVH —
// this is the layout contract the compute kernel depends on.
struct PackedHit
{
   float dist = 0.f;
   uint32_t tri = 0;
};

bool PackedRayBox(const float *node0, const float *node1, const float ro[3], const float invDir[3], float &nearT, float &farT)
{
   nearT = -FLT_MAX;
   farT = FLT_MAX;
   for (int axis = 0; axis < 3; axis++)
   {
      const float t0 = (node0[axis] - ro[axis]) * invDir[axis];
      const float t1 = (node1[axis] - ro[axis]) * invDir[axis];
      nearT = max(nearT, min(t0, t1));
      farT = min(farT, max(t0, t1));
   }
   return farT >= nearT;
}

uint32_t PackedUint(const vector<float> &data, const size_t index)
{
   uint32_t v;
   const float f = data[index];
   memcpy(&v, &f, sizeof(v));
   return v;
}

uint32_t PackedTriIndexAt(const vector<float> &triIndices, const uint32_t i) { return PackedUint(triIndices, (i / 4) * 4 + (i % 4)); }

bool PackedIntersectTri(const BakeGpuSceneData &data, const uint32_t tri, const float ro[3], const float rd[3], const float maxDist, PackedHit &hit)
{
   const uint32_t ia = PackedUint(data.triangles, tri * 4 + 0);
   const uint32_t ib = PackedUint(data.triangles, tri * 4 + 1);
   const uint32_t ic = PackedUint(data.triangles, tri * 4 + 2);
   const float *a = &data.vertices[ia * 8];
   const float *b = &data.vertices[ib * 8];
   const float *c = &data.vertices[ic * 8];
   const float e1[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] };
   const float e2[3] = { c[0] - a[0], c[1] - a[1], c[2] - a[2] };
   const float px = rd[1] * e2[2] - rd[2] * e2[1];
   const float py = rd[2] * e2[0] - rd[0] * e2[2];
   const float pz = rd[0] * e2[1] - rd[1] * e2[0];
   const float det = e1[0] * px + e1[1] * py + e1[2] * pz;
   if (fabsf(det) < 1e-12f)
      return false;
   const float invDet = 1.f / det;
   const float tx = ro[0] - a[0], ty = ro[1] - a[1], tz = ro[2] - a[2];
   const float u = (tx * px + ty * py + tz * pz) * invDet;
   if (u < 0.f || u > 1.f)
      return false;
   const float qx = ty * e1[2] - tz * e1[1];
   const float qy = tz * e1[0] - tx * e1[2];
   const float qz = tx * e1[1] - ty * e1[0];
   const float v = (rd[0] * qx + rd[1] * qy + rd[2] * qz) * invDet;
   if (v < 0.f || u + v > 1.f)
      return false;
   const float t = (e2[0] * qx + e2[1] * qy + e2[2] * qz) * invDet;
   if (t < 0.f || t >= maxDist || t >= hit.dist)
      return false;
   hit.dist = t;
   hit.tri = tri;
   return true;
}

bool PackedIntersect(const BakeGpuSceneData &data, const float ro[3], const float rd[3], const float maxDist, PackedHit &hit)
{
   const float invDir[3] = { rd[0] != 0.f ? 1.f / rd[0] : FLT_MAX, rd[1] != 0.f ? 1.f / rd[1] : FLT_MAX, rd[2] != 0.f ? 1.f / rd[2] : FLT_MAX };
   hit.dist = maxDist;
   bool found = false;
   vector<uint32_t> stack;
   float nearT = 0.f, farT = 0.f;
   if (!PackedRayBox(&data.nodes[0], &data.nodes[4], ro, invDir, nearT, farT) || nearT >= hit.dist || farT < 0.f)
      return false;
   stack.push_back(0);
   while (!stack.empty())
   {
      const uint32_t nodeIndex = stack.back();
      stack.pop_back();
      const uint32_t info0 = PackedUint(data.nodes, nodeIndex * 8 + 3);
      const uint32_t info1 = PackedUint(data.nodes, nodeIndex * 8 + 7);
      if ((info1 & 0x80000000u) != 0)
      {
         const uint32_t triStart = info0;
         const uint32_t triCount = info1 & 0x7fffffffu;
         for (uint32_t i = 0; i < triCount; i++)
            if (PackedIntersectTri(data, PackedTriIndexAt(data.triIndices, triStart + i), ro, rd, hit.dist, hit))
               found = true;
         continue;
      }
      float ln = 0.f, lf = 0.f, rn = 0.f, rf = 0.f;
      if (PackedRayBox(&data.nodes[info0 * 8], &data.nodes[info0 * 8 + 4], ro, invDir, ln, lf) && ln < hit.dist && lf >= 0.f)
         stack.push_back(info0);
      if (PackedRayBox(&data.nodes[info1 * 8], &data.nodes[info1 * 8 + 4], ro, invDir, rn, rf) && rn < hit.dist && rf >= 0.f)
         stack.push_back(info1);
   }
   return found;
}

} // namespace

TEST_CASE("Bake GPU scene packing preserves traversal and attributes")
{
   BakeScene scene;
   AppendHorizontalFloor(scene, 0.f);
   AppendVerticalWall(scene, 20.f);
   AppendCard(scene, 40.f, 0.5f, true, "TranslucentCard");
   BakeScene::LightEntry light;
   light.posX = 10.f;
   light.posY = 20.f;
   light.posZ = 30.f;
   light.colorR = 1.f;
   light.colorG = 0.5f;
   light.colorB = 0.25f;
   light.intensity = 2.5f;
   light.falloff = 120.f;
   light.emitterRadius = 4.f;
   scene.lights.push_back(light);
   BakeBvh bvh(scene.vertices, scene.indices);

   BakeReceiverSurface surface;
   surface.success = true;
   surface.width = 1;
   surface.height = 1;
   surface.coverage = { 1 };
   surface.texels.push_back({});

   const BakeGpuSceneData data = BakeGpuScene::Pack(scene, surface, bvh);
   REQUIRE(data.success);
   CHECK(data.nodes.size() == bvh.GetNodeCount() * 8);
   CHECK(data.triangles.size() == (scene.indices.size() / 3) * 4);
   CHECK(data.vertices.size() == scene.vertices.size() * 8);
   CHECK(data.parts.size() == scene.parts.size() * 8);

   SUBCASE("packed traversal matches the source BVH on random rays")
   {
      uint32_t rngState = 12345;
      const auto nextFloat = [&rngState]()
      {
         rngState = rngState * 1664525u + 1013904223u;
         return static_cast<float>((rngState >> 8) & 0xffffff) * (1.f / 16777216.f);
      };
      uint32_t mismatchCount = 0;
      uint32_t hitCount = 0;
      for (int ray = 0; ray < 2000; ray++)
      {
         const float ro[3] = { (nextFloat() - 0.5f) * 150.f, (nextFloat() - 0.5f) * 150.f, (nextFloat() - 0.5f) * 150.f };
         float dx = nextFloat() - 0.5f, dy = nextFloat() - 0.5f, dz = nextFloat() - 0.5f;
         const float len = sqrtf(dx * dx + dy * dy + dz * dz) + 1e-9f;
         const float rd[3] = { dx / len, dy / len, dz / len };
         BakeBvh::Hit refHit;
         refHit.dist = 2000.f;
         const bool refFound = bvh.Intersect(Vertex3Ds(ro[0], ro[1], ro[2]), Vertex3Ds(rd[0], rd[1], rd[2]), 2000.f, refHit);
         PackedHit packHit;
         const bool packFound = PackedIntersect(data, ro, rd, 2000.f, packHit);
         if (refFound != packFound)
            mismatchCount++;
         else if (refFound)
         {
            hitCount++;
            if (packHit.tri != refHit.tri || fabsf(packHit.dist - refHit.dist) > 0.001f)
               mismatchCount++;
         }
      }
      CHECK(hitCount > 200); // the test is meaningful only if a good fraction of rays hit
      CHECK(mismatchCount == 0);
   }

   SUBCASE("light records match extraction data")
   {
      REQUIRE(data.lights.size() == 8);
      CHECK(data.lightCount == 1);
      CHECK(data.lights[0] == doctest::Approx(10.f));
      CHECK(data.lights[1] == doctest::Approx(20.f));
      CHECK(data.lights[2] == doctest::Approx(30.f));
      CHECK(data.lights[3] == doctest::Approx(4.f));
      const float luminance = 1.f * 0.2126f + 0.5f * 0.7152f + 0.25f * 0.0722f;
      CHECK(data.lights[4] == doctest::Approx(2.5f * luminance));
      CHECK(data.lights[5] == doctest::Approx(120.f));
   }

   SUBCASE("part attributes match extraction data")
   {
      // Card is the third span: translucent material, occluder, no alpha texture
      const float opacity = data.parts[2 * 8 + 0];
      const float rectIndex = data.parts[2 * 8 + 2];
      const float occluder = data.parts[2 * 8 + 3];
      const float materialIndex = data.parts[2 * 8 + 4];
      CHECK(opacity == doctest::Approx(0.5f));
      CHECK(rectIndex == doctest::Approx(-1.f));
      CHECK(occluder == doctest::Approx(1.f));
      CHECK(materialIndex == doctest::Approx(static_cast<float>(scene.parts[2].materialIndex)));
   }
}

TEST_CASE("Bake invalidation keys classify scene changes")
{
   BakeScene scene;
   AppendCard(scene, 0.f, 1.f, false, "Ground");
   AppendVerticalWall(scene, 50.f);
   scene.renderVertices = scene.vertices;
   scene.partOwners.resize(3, nullptr);
   scene.partInvSpaceTransforms.resize(3);
   scene.partInvSpaceTransforms[1] = Matrix3D::MatrixIdentity();
   scene.partInvSpaceTransforms[2] = Matrix3D::MatrixIdentity();
   BakeScene::LightEntry light;
   light.posX = 10.f;
   light.posY = 20.f;
   light.posZ = 100.f;
   light.intensity = 1.f;
   light.emitterRadius = 5.f;
   scene.lights.push_back(light);

   uint64_t atlasKey = 0;
   uint64_t bakeKey = 0;
   ComputeBakeKeys(scene, atlasKey, bakeKey);

   SUBCASE("keys are deterministic for identical content")
   {
      uint64_t atlasKey2 = 0;
      uint64_t bakeKey2 = 0;
      ComputeBakeKeys(scene, atlasKey2, bakeKey2);
      CHECK(atlasKey2 == atlasKey);
      CHECK(bakeKey2 == bakeKey);
   }

   SUBCASE("rigid moves keep the atlas key but change the bake key")
   {
      BakeScene moved = scene;
      const float dx = 37.f;
      const float dy = -11.f;
      for (Vertex3D_NoTex2 &v : moved.vertices)
      {
         v.x += dx;
         v.y += dy;
      }
      // renderVertices are pose-independent and must stay as they are
      moved.lights[0].posX += dx;
      moved.lights[0].posY += dy;
      uint64_t atlasKey2 = 0;
      uint64_t bakeKey2 = 0;
      ComputeBakeKeys(moved, atlasKey2, bakeKey2);
      CHECK(atlasKey2 == atlasKey);
      CHECK(bakeKey2 != bakeKey);
   }

   SUBCASE("shape edits change the atlas key")
   {
      BakeScene reshaped = scene;
      reshaped.renderVertices[0].x += 5.f;
      uint64_t atlasKey2 = 0;
      uint64_t bakeKey2 = 0;
      ComputeBakeKeys(reshaped, atlasKey2, bakeKey2);
      CHECK(atlasKey2 != atlasKey);
   }

   SUBCASE("light moves keep the atlas key but change the bake key")
   {
      BakeScene lightMoved = scene;
      lightMoved.lights[0].posZ += 25.f;
      uint64_t atlasKey2 = 0;
      uint64_t bakeKey2 = 0;
      ComputeBakeKeys(lightMoved, atlasKey2, bakeKey2);
      CHECK(atlasKey2 == atlasKey);
      CHECK(bakeKey2 != bakeKey);
   }

   SUBCASE("occluder material changes keep the atlas key but change the bake key")
   {
      BakeScene matChanged = scene;
      matChanged.materials[0].transmission = 0.5f;
      uint64_t atlasKey2 = 0;
      uint64_t bakeKey2 = 0;
      ComputeBakeKeys(matChanged, atlasKey2, bakeKey2);
      CHECK(atlasKey2 == atlasKey);
      CHECK(bakeKey2 != bakeKey);
   }
}

TEST_CASE("Bake UV importance weighting reallocates texel density by orientation")
{
   // One horizontal playfield-like receiver and one vertical receiver of identical area: the
   // weighted allocation must chart the horizontal one at a higher effective texel density.
   auto appendReceiverQuad = [](BakeScene &scene, const bool horizontal, const char *name)
   {
      BakeScene::MaterialData material;
      material.opacity = 1.f;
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

      const uint32_t base = static_cast<uint32_t>(scene.vertices.size());
      constexpr float h = 100.f;
      if (horizontal)
      {
         scene.vertices.push_back({ -h, -h, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f });
         scene.vertices.push_back({ h, -h, 0.f, 0.f, 0.f, 1.f, 1.f, 0.f });
         scene.vertices.push_back({ h, h, 0.f, 0.f, 0.f, 1.f, 1.f, 1.f });
         scene.vertices.push_back({ -h, h, 0.f, 0.f, 0.f, 1.f, 0.f, 1.f });
      }
      else
      {
         scene.vertices.push_back({ 0.f, -h, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f });
         scene.vertices.push_back({ 0.f, h, 0.f, 1.f, 0.f, 0.f, 1.f, 0.f });
         scene.vertices.push_back({ 0.f, h, 2.f * h, 1.f, 0.f, 0.f, 1.f, 1.f });
         scene.vertices.push_back({ 0.f, -h, 2.f * h, 1.f, 0.f, 0.f, 0.f, 1.f });
      }
      scene.indices.insert(scene.indices.end(), { base, base + 1, base + 2, base, base + 2, base + 3 });
      const uint32_t partIndex = static_cast<uint32_t>(scene.parts.size());
      scene.triPartIndex.insert(scene.triPartIndex.end(), { partIndex, partIndex });
      scene.parts.push_back(part);
   };

   // Squared effective density (atlas UV area per world area) of one scene part
   auto measureDensity2 = [](const BakeUvLayout &uv, const uint32_t partIndex)
   {
      double uvArea = 0.0;
      double worldArea = 0.0;
      for (size_t tri = 0; tri + 2 < uv.indices.size(); tri += 3)
      {
         if (uv.triScenePartIndex[tri / 3] != partIndex)
            continue;
         const BakeUvVertex &a = uv.vertices[uv.indices[tri]];
         const BakeUvVertex &b = uv.vertices[uv.indices[tri + 1]];
         const BakeUvVertex &c = uv.vertices[uv.indices[tri + 2]];
         uvArea += 0.5 * fabs((b.u - a.u) * (c.v - a.v) - (c.u - a.u) * (b.v - a.v));
         const float e1x = b.x - a.x, e1y = b.y - a.y, e1z = b.z - a.z;
         const float e2x = c.x - a.x, e2y = c.y - a.y, e2z = c.z - a.z;
         const float nx = e1y * e2z - e1z * e2y;
         const float ny = e1z * e2x - e1x * e2z;
         const float nz = e1x * e2y - e1y * e2x;
         worldArea += 0.5 * sqrt(nx * nx + ny * ny + nz * nz);
      }
      return worldArea > 0.0 ? uvArea / worldArea : 0.0;
   };

   BakeScene scene;
   appendReceiverQuad(scene, true, "Ground");
   appendReceiverQuad(scene, false, "Wall");

   BakeUvOptions uvOptions;
   uvOptions.texelsPerUnit = 0.25f;
   uvOptions.padding = 2;
   const BakeUvLayout uv = BakeUV::Generate(scene, uvOptions);
   REQUIRE(uv.success);
   const double ground = measureDensity2(uv, 0);
   const double wall = measureDensity2(uv, 1);
   REQUIRE(ground > 0.0);
   REQUIRE(wall > 0.0);
   // Tier scales are x2 for the playfield-like horizontal quad and x0.5 for the vertical one,
   // a x4 density ratio (x16 in squared area terms), exactly reproduced since the UV mapping
   // is continuous. Normalization is area-weighted and both parts have the same area.
   CHECK(sqrt(ground / wall) == doctest::Approx(4.0).epsilon(0.05));

   uvOptions.importanceWeighting = false;
   const BakeUvLayout uniform = BakeUV::Generate(scene, uvOptions);
   REQUIRE(uniform.success);
   const double uniformGround = measureDensity2(uniform, 0);
   const double uniformWall = measureDensity2(uniform, 1);
   REQUIRE(uniformWall > 0.0);
   CHECK(sqrt(uniformGround / uniformWall) == doctest::Approx(1.0).epsilon(0.05));
}

TEST_CASE("Bake scene extraction excludes parts outside the playfield volume")
{
   PinTable *const table = CreateTestTable();
   table->m_right = 952.f;
   table->m_bottom = 2162.f;
   auto makeQuadPrimitive = [&table](const float z, const char *name)
   {
      Primitive *const prim = Primitive::COMCreate();
      prim->Init(100.f, 100.f, false);
      prim->SetName(name);
      prim->m_d.m_staticRendering = true;
      prim->m_d.m_visible = true;
      prim->m_d.m_vSize = Vertex3Ds(1.f, 1.f, 1.f);
      prim->m_mesh.m_vertices.clear();
      prim->m_mesh.m_indices.clear();
      prim->m_mesh.m_vertices.push_back({ -5.f, -5.f, z, 0.f, 0.f, 1.f, 0.f, 0.f });
      prim->m_mesh.m_vertices.push_back({ 5.f, -5.f, z, 0.f, 0.f, 1.f, 1.f, 0.f });
      prim->m_mesh.m_vertices.push_back({ 5.f, 5.f, z, 0.f, 0.f, 1.f, 1.f, 1.f });
      prim->m_mesh.m_vertices.push_back({ -5.f, 5.f, z, 0.f, 0.f, 1.f, 0.f, 1.f });
      prim->m_mesh.m_indices.insert(prim->m_mesh.m_indices.end(), { 0, 1, 2, 0, 2, 3 });
      table->AddPart(prim);
      return prim;
   };
   // Inside the volume: on the playfield surface
   makeQuadPrimitive(0.f, "InsideLow");
   // Inside the volume: below the playfield within one glass height (lower playfield level)
   makeQuadPrimitive(-100.f, "InsideLower");
   // Outside: far above the glass (210 VPU authored default)
   makeQuadPrimitive(2000.f, "AboveGlass");
   // Outside: far beyond the table rect side
   {
      Primitive *const prim = makeQuadPrimitive(0.f, "FarSide");
      prim->m_d.m_vPosition.x = 100000.f;
   }
   // Straddling: one triangle inside the table rect, one far beyond its side. The baked half keeps
   // its bake data while the outside half must still render (unbaked) instead of being dropped.
   {
      Primitive *const prim = Primitive::COMCreate();
      prim->Init(100.f, 100.f, false);
      prim->SetName("Straddling");
      prim->m_d.m_staticRendering = true;
      prim->m_d.m_visible = true;
      prim->m_d.m_vSize = Vertex3Ds(1.f, 1.f, 1.f);
      prim->m_mesh.m_vertices.clear();
      prim->m_mesh.m_indices.clear();
      prim->m_mesh.m_vertices.push_back({ -5.f, -5.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f });
      prim->m_mesh.m_vertices.push_back({ 5.f, -5.f, 0.f, 0.f, 0.f, 1.f, 1.f, 0.f });
      prim->m_mesh.m_vertices.push_back({ 5.f, 5.f, 0.f, 0.f, 0.f, 1.f, 1.f, 1.f });
      prim->m_mesh.m_vertices.push_back({ 100000.f, -5.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f });
      prim->m_mesh.m_vertices.push_back({ 100010.f, -5.f, 0.f, 0.f, 0.f, 1.f, 1.f, 0.f });
      prim->m_mesh.m_vertices.push_back({ 100010.f, 5.f, 0.f, 0.f, 0.f, 1.f, 1.f, 1.f });
      prim->m_mesh.m_indices.insert(prim->m_mesh.m_indices.end(), { 0, 1, 2, 3, 4, 5 });
      table->AddPart(prim);
   }

   const std::unique_ptr<BakeScene> scene = BakeScene::Extract(table);
   REQUIRE(scene != nullptr);
   CHECK(scene->stats.skippedOutsidePlayfieldCount == 2);
   CHECK(scene->stats.skippedRoomSpaceCount == 0);
   // Only the in-volume triangles survive: the two in-volume quads (2 triangles each) plus the
   // in-volume half of the straddling primitive
   CHECK(scene->indices.size() / 3 == 5);
   // The outside half is not a receiver but stays available for the unbaked render copy faces
   size_t unbakedTriangles = 0;
   size_t spansWithUnbaked = 0;
   for (const BakeScene::PartSpan &span : scene->parts)
   {
      unbakedTriangles += span.unbakedIndices.size() / 3;
      spansWithUnbaked += span.unbakedIndices.empty() ? 0 : 1;
   }
   CHECK(unbakedTriangles == 1);
   CHECK(spansWithUnbaked == 1);
   table->Release();
}
