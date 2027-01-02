// license:GPLv3+

#include "core/stdafx.h"
#include "../vpx-test.h"
#include "core/VPApp.h"
#include "doctest.h"
#include "parts/PBRConversion.h"
#include "parts/Material.h"
#include "parts/light.h"
#include "parts/pintable.h"

TEST_CASE("PBR conversion: legacy roughness to perceptual roughness")
{
   CHECK(PBRLegacyRoughnessToPerceptual(0.f) == doctest::Approx(0.84f).epsilon(0.05));
   CHECK(PBRLegacyRoughnessToPerceptual(1.f) == doctest::Approx(0.18f).epsilon(0.05));
   CHECK(PBRLegacyRoughnessToPerceptual(0.5f) < PBRLegacyRoughnessToPerceptual(0.4f)); // monotone decreasing
}

TEST_CASE("PBR conversion: material in-place mapping")
{
   Material basic;
   basic.m_type = Material::MaterialType::BASIC;
   basic.m_fRoughness = 0.5f;
   basic.m_fOpacity = 0.5f;
   PBRConvertMaterial(&basic, {});
   CHECK(basic.m_type == Material::MaterialType::PBR);
   CHECK(basic.m_fMetallic == 0.f);
   CHECK(basic.m_fOcclusion == 1.f);
   CHECK(basic.m_fEmissionIntensity == 1.f);
   CHECK(basic.m_cEmission == 0);
   CHECK(basic.m_fOpacity == 0.5f); // untouched
   CHECK(basic.m_fRoughness == doctest::Approx(0.42f).epsilon(0.05));

   Material metal;
   metal.m_type = Material::MaterialType::METAL;
   PBRConvertMaterial(&metal, {});
   CHECK(metal.m_fMetallic == 1.f);

   Material alreadyPBR;
   alreadyPBR.m_type = Material::MaterialType::PBR;
   alreadyPBR.m_fMetallic = 0.3f;
   PBRConvertMaterial(&alreadyPBR, {});
   CHECK(alreadyPBR.m_fMetallic == 0.3f); // untouched

   Material glossy;
   glossy.m_type = Material::MaterialType::BASIC;
   glossy.m_cGlossy = 0xFFFFFF;
   PBRConvertMaterialOptions opts;
   opts.deriveMetallicFromGlossy = true;
   PBRConvertMaterial(&glossy, opts);
   CHECK(glossy.m_fMetallic == doctest::Approx(1.f));
}

TEST_CASE("PBR conversion: part capability")
{
   CHECK(PBRIsCapablePart(ItemTypeEnum::eItemGate));
   CHECK(PBRIsCapablePart(ItemTypeEnum::eItemTrigger));
   CHECK(PBRIsCapablePart(ItemTypeEnum::eItemKicker));
   CHECK(PBRIsCapablePart(ItemTypeEnum::eItemSurface));
   CHECK(PBRIsCapablePart(ItemTypeEnum::eItemBumper));
   CHECK(PBRIsCapablePart(ItemTypeEnum::eItemPrimitive));
   CHECK(PBRIsCapablePart(ItemTypeEnum::eItemRamp));
   CHECK(PBRIsCapablePart(ItemTypeEnum::eItemRubber));
   CHECK(PBRIsCapablePart(ItemTypeEnum::eItemSpinner));
   CHECK(PBRIsCapablePart(ItemTypeEnum::eItemFlipper));
   CHECK(PBRIsCapablePart(ItemTypeEnum::eItemHitTarget));
   CHECK(PBRIsCapablePart(ItemTypeEnum::eItemPlunger));
   CHECK(PBRIsCapablePart(ItemTypeEnum::eItemDecal));
   CHECK_FALSE(PBRIsCapablePart(ItemTypeEnum::eItemFlasher));
   CHECK_FALSE(PBRIsCapablePart(ItemTypeEnum::eItemLight));
   CHECK_FALSE(PBRIsCapablePart(ItemTypeEnum::eItemTimer));
   CHECK_FALSE(PBRIsCapablePart(ItemTypeEnum::eItemDispReel));
   CHECK_FALSE(PBRIsCapablePart(ItemTypeEnum::eItemLightSeq));
   CHECK_FALSE(PBRIsCapablePart(ItemTypeEnum::eItemTextbox));
   CHECK_FALSE(PBRIsCapablePart(ItemTypeEnum::eItemBall));
}

static void CheckThinSurfaceTransmissionMaterials(const PinTable *table, const char *file)
{
   bool foundPlastic = false;
   for (const Material *mat : table->m_materials)
   {
      CAPTURE(file);
      CAPTURE(mat->m_name);
      if (mat->m_name == "Plastic Glossy"s)
      {
         foundPlastic = true;
         CHECK(mat->m_type == Material::MaterialType::PBR);
         CHECK(mat->m_fMetallic == doctest::Approx(0.f));
         // Opaque dielectric plastic by design: no thin-surface transmission, the reflectiveness
         // of the legacy metal parameter being carried by the clearcoat lobe instead
         CHECK(mat->m_fWrapLighting == doctest::Approx(0.f));
         CHECK(mat->m_fClearcoat >= 0.5f);
      }
      else if (mat->m_name.rfind("Plastic", 0) == 0)
      {
         foundPlastic = true;
         CHECK(mat->m_type == Material::MaterialType::PBR);
         CHECK(mat->m_fMetallic == doctest::Approx(0.f));
         CHECK(mat->m_fWrapLighting >= 0.25f);
      }
      if (mat->m_name == "Opacity80"s)
      {
         CHECK(mat->m_type == Material::MaterialType::PBR);
         CHECK(mat->m_fMetallic == doctest::Approx(0.f));
         CHECK(mat->m_fWrapLighting >= 0.35f);
      }
   }
   CHECK(foundPlastic);
}

TEST_CASE("PBR conversion: bundled plastics use thin-surface transmission")
{
   for (const char *file : { "blankTable.vpz", "strippedTable.vpz", "exampleTable.vpz", "lightSeqTable.vpz" })
   {
      CComObject<PinTable> *table;
      CComObject<PinTable>::CreateInstance(&table);
      table->AddRef();
      TestFileFeedback feedback;
      const std::filesystem::path filePath = g_app->m_fileLocator.GetAppPath(FileLocator::AppSubFolder::Assets, file);
      INFO("Loading bundled table '", file, "'");
      REQUIRE(SUCCEEDED(table->LoadGameFromFilename(filePath, feedback)));
      CheckThinSurfaceTransmissionMaterials(table, file);
      table->Release();
   }
}

TEST_CASE("PBR conversion: test asset plastics use thin-surface transmission")
{
   for (const char *file : { "test000-default-table.vpx" })
   {
      CComObject<PinTable> *table;
      CComObject<PinTable>::CreateInstance(&table);
      table->AddRef();
      TestFileFeedback feedback;
      INFO("Loading test table '", file, "'");
      REQUIRE(SUCCEEDED(table->LoadGameFromFilename(GetAssetPath() / file, feedback)));
      CheckThinSurfaceTransmissionMaterials(table, file);
      table->Release();
   }
}

TEST_CASE("PBR conversion: stock test table is converted")
{
   CComObject<PinTable> *table;
   CComObject<PinTable>::CreateInstance(&table);
   table->AddRef();
   TestFileFeedback feedback;
   REQUIRE(SUCCEEDED(table->LoadGameFromFilename(GetAssetPath() / "test000-default-table.vpx", feedback)));

   int legacyMaterials = 0;
   for (Material *mat : table->m_materials)
   {
      if (mat->m_type == Material::MaterialType::PBR)
         continue;
      vector<WhereUsedInfo> used;
      table->ShowWhereMaterialUsed(used, mat);
      int visualUsers = 0, physicsUsers = 0;
      for (const WhereUsedInfo &use : used)
         (use.whereUsedPropertyName.find("hysics") != string::npos ? physicsUsers : visualUsers)++;
      const string lowerName = lowerCase(mat->m_name);
      if ((visualUsers == 0 && physicsUsers > 0) || lowerName.find("physics") != string::npos)
         continue;
      CAPTURE(mat->m_name);
      legacyMaterials++;
   }

   int convertibleHaloLights = 0, pbrLights = 0;
   for (IEditable *part : table->GetParts())
   {
      if (part->GetItemType() != ItemTypeEnum::eItemLight)
         continue;
      Light *const light = static_cast<Light *>(part);
      if (light->m_d.m_type == LightType::PBR)
         pbrLights++;
      const bool scene = light->GetCurrentHeight() > table->m_glassTopHeight;
      const bool insert = !scene && PBRIsInsertLight(light->GetCurrentHeight(), light->m_d.m_falloff, 50.f);
      if (light->m_d.m_type == LightType::Halo && !light->m_desktopBackdrop && !light->m_d.m_imageMode && !insert)
      {
         CAPTURE(light->GetName());
         convertibleHaloLights++;
      }
   }

   CHECK(legacyMaterials == 0);
   CHECK(convertibleHaloLights == 0);
   CHECK(pbrLights == 4);
   table->Release();
}
