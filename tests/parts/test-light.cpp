// license:GPLv3+

#include "core/stdafx.h"
#include "../vpx-test.h"

#include "bake/BakeScene.h"
#include "parts/pintable.h"
#include "parts/light.h"

#include "doctest.h"

TEST_CASE("Light part")
{
   PinTable* const table = CreateTestTable();

   SUBCASE("BIFF save/load round-trip")
   {
      Light* const light = Light::COMCreate();
      light->Init(100.f, 200.f, false);
      light->SetName("Light1");
      light->m_d.m_height = 40.f;
      light->m_d.m_szSurface = "surface1";
      light->m_d.m_falloff = 60.f;
      light->m_d.m_falloff_power = 2.5f;
      light->m_d.m_intensity = 3.f;
      light->m_d.m_fadeSpeedUp = 0.2f;
      light->m_d.m_fadeSpeedDown = 0.3f;
      light->m_d.m_state = 1.f;
      light->m_d.m_rgblinkpattern = "pattern01";
      light->m_d.m_blinkinterval = 125;
      light->m_d.m_color = RGB(255, 200, 100);
      light->m_d.m_color2 = RGB(10, 20, 30);
      light->m_d.m_shape = ShapeCustom;
      light->m_d.m_depthBias = 4.f;
      light->m_d.m_showReflectionOnBall = false;
      light->m_d.m_imageMode = true;
      light->m_d.m_type = LightType::Halo;
      light->m_d.m_bulbHaloHeight = 35.f;
      light->m_d.m_transmissionScale = 0.8f;
      light->m_d.m_modulate_vs_add = 0.99f;
      light->m_d.m_showBulbMesh = true;
      light->m_d.m_staticBulbMesh = true;
      light->m_d.m_meshRadius = 22.f;
      light->m_d.m_shadows = RAYTRACED_BALL_SHADOWS;
      light->m_d.m_fader = FADER_INCANDESCENT;
      light->m_d.m_szImage = "light.png";
      light->m_d.m_visible = false;
      light->m_timerEnabled = true;
      light->m_timerInterval = 55;
      table->AddPart(light);
      light->Release();

      const InMemStream saved = SavePartToStream(light);

      Light* const copy = Light::COMCreate();
      LoadPartFromStream(copy, saved);

      CHECK(copy->GetName() == "Light1");
      CHECK(copy->m_d.m_vCenter.x == 100.f);
      CHECK(copy->m_d.m_vCenter.y == 200.f);
      CHECK(copy->m_d.m_height == 40.f);
      CHECK(copy->m_d.m_szSurface == "surface1");
      CHECK(copy->m_d.m_falloff == 60.f);
      CHECK(copy->m_d.m_falloff_power == 2.5f);
      CHECK(copy->m_d.m_intensity == 3.f);
      CHECK(copy->m_d.m_fadeSpeedUp == 0.2f);
      CHECK(copy->m_d.m_fadeSpeedDown == 0.3f);
      CHECK(copy->m_d.m_state == 1.f);
      CHECK(copy->m_d.m_rgblinkpattern == "pattern01");
      CHECK(copy->m_d.m_blinkinterval == 125);
      CHECK(copy->m_d.m_color == RGB(255, 200, 100));
      CHECK(copy->m_d.m_color2 == RGB(10, 20, 30));
      CHECK(copy->m_d.m_shape == ShapeCustom);
      CHECK(copy->m_d.m_depthBias == 4.f);
      CHECK(copy->m_d.m_showReflectionOnBall == false);
      CHECK(copy->m_d.m_imageMode == true);
      CHECK(copy->m_d.m_type == LightType::Halo);
      CHECK(copy->m_d.m_bulbHaloHeight == 35.f);
      CHECK(copy->m_d.m_transmissionScale == 0.8f);
      CHECK(copy->m_d.m_modulate_vs_add == 0.99f);
      CHECK(copy->m_d.m_showBulbMesh == true);
      CHECK(copy->m_d.m_staticBulbMesh == true);
      CHECK(copy->m_d.m_meshRadius == 22.f);
      CHECK(copy->m_d.m_shadows == RAYTRACED_BALL_SHADOWS);
      CHECK(copy->m_d.m_fader == FADER_INCANDESCENT);
      CHECK(copy->m_d.m_szImage == "light.png");
      CHECK(copy->m_d.m_visible == false);
      CHECK(copy->m_timerEnabled == true);
      CHECK(copy->m_timerInterval == 55);

      // The custom shape's drag points round-trip through the stream
      REQUIRE(copy->m_curve.GetPoints().size() == light->m_curve.GetPoints().size());
      CHECK(copy->m_curve.GetPoints()[0]->GetX() == doctest::Approx(light->m_curve.GetPoints()[0]->GetX()));
      CHECK(copy->m_curve.GetPoints()[0]->GetY() == doctest::Approx(light->m_curve.GetPoints()[0]->GetY()));

      CHECK(StreamsEqual(saved, SavePartToStream(copy)));

      copy->Release();
   }

   SUBCASE("CopyForPlay preserves the serialized state")
   {
      Light* const light = Light::COMCreate();
      light->Init(50.f, 60.f, false);
      light->SetName("Light2");
      light->m_d.m_intensity = 7.f;
      table->AddPart(light);
      light->Release();

      Light* const liveCopy = light->CopyForPlay();
      CHECK(StreamsEqual(SavePartToStream(light), SavePartToStream(liveCopy)));
      liveCopy->Release();
   }

   SUBCASE("legacy Bulb script property maps to the light type")
   {
      Light* const light = Light::COMCreate();
      light->Init(10.f, 20.f, false);
      light->SetName("BulbCompatLight");
      table->AddPart(light);
      light->Release();

      CHECK(SUCCEEDED(light->put_Bulb(VARIANT_TRUE)));
      CHECK(light->m_d.m_type == LightType::Halo);
      CHECK(SUCCEEDED(light->put_Bulb(VARIANT_FALSE)));
      CHECK(light->m_d.m_type == LightType::Classic);
   }

   SUBCASE("PBR light extraction for direct light baking")
   {
      // Extraction filters emitters outside the playfield volume: give the bare test table real dimensions
      table->m_right = 952.f;
      table->m_bottom = 2162.f;
      Light* const light = Light::COMCreate();
      light->Init(100.f, 200.f, false);
      light->SetName("BakedPbrLight");
      light->m_d.m_type = LightType::PBR;
      light->m_d.m_height = 30.f;
      light->m_d.m_falloff = 80.f;
      light->m_d.m_intensity = 4.f;
      light->m_d.m_intensity_scale = 0.5f;
      light->m_d.m_color = RGB(255, 128, 64);
      light->m_d.m_lightRadius = 6.f;
      light->m_d.m_visible = true;
      table->AddPart(light);
      light->Release();

      const std::unique_ptr<BakeScene> scene = BakeScene::Extract(table);
      REQUIRE(scene != nullptr);
      REQUIRE(scene->lights.size() == 1);
      const BakeScene::LightEntry& entry = scene->lights[0];
      CHECK(entry.owner == light);
      CHECK(entry.posX == doctest::Approx(100.f));
      CHECK(entry.posY == doctest::Approx(200.f));
      CHECK(entry.posZ == doctest::Approx(30.f));
      CHECK(entry.intensity == doctest::Approx(2.f));
      CHECK(entry.falloff == doctest::Approx(80.f));
      CHECK(entry.emitterRadius == doctest::Approx(6.f));
      CHECK(entry.colorR > entry.colorG);
      CHECK(entry.colorG > entry.colorB);
   }

   SUBCASE("editor transforms")
   {
      Light* const light = Light::COMCreate();
      light->Init(10.f, 20.f, false);
      light->SetName("Light3");
      table->AddPart(light);
      light->Release();

      CHECK(light->GetCenter().x == 10.f);
      CHECK(light->GetCenter().y == 20.f);
      light->Translate(Vertex2D(1.f, 1.f));
      CHECK(light->GetCenter().x == 11.f);
      CHECK(light->GetCenter().y == 21.f);
   }

   table->Release();
}
