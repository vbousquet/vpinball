// license:GPLv3+

#include "core/stdafx.h"
#include "../vpx-test.h"

#include "doctest.h"

#include "core/VPApp.h"
#include "core/editablereg.h"
#include "parts/Material.h"
#include "parts/light.h"
#include "parts/pintable.h"
#include "parts/primitive.h"
#include "renderer/Renderer.h"
#include "utils/color.h"

#include <fstream>
#include "plugins/MsgPluginManager.h"
using namespace MsgPI;

// PBR shading conformance renders (step 5 of the new renderer plan): a metallic/roughness sphere matrix of directly
// authored PBR materials under controlled lighting, validated quantitatively through the shading term isolation
// bitmask (RenderDevice::m_pbrShadingMask) and a white furnace scenario.
//
// - White furnace: a uniform environment must be conserved: white spheres show a flat response (no rim growth or
//   darkening), independent of roughness, the white metal matching the white dielectric. Deviations measure the
//   energy consistency of the split-sum weighting (DFG, kd coupling, multiscatter, occlusion), independent of the
//   prefilter kernel (a uniform input convolves to itself whatever the lobe).
// - Structured environment matrix: the metal contrast must sharpen steadily as roughness decreases. The numerical
//   luminance/contrast table is reported as the baseline the prefilter and BRDF steps are validated against.
// - Isolation: with no direct light in the scene, the direct-only mask must render black and the IBL-only mask must
//   render the full shading unchanged; with no emission the emission-only mask must render black.
//
// The renders are kept (pbr-conf-*.webp) for visual review.

namespace
{

constexpr int numRough = 6; // roughness 0, 0.2, ..., 1
constexpr float sphereRadius = 55.f, sphereSpacing = 140.f, sphereLeft = 150.f, sphereZ = sphereRadius + 2.f;
constexpr float dielectricY = 400.f, metalY = 620.f;

string s_backend; // BGFX backend to render with (empty for the default one)

Vertex2D MatrixSpherePos(const int row, const int i)
{
   return { sphereLeft + sphereSpacing * (float)i, row == 0 ? dielectricY : metalY };
}

Material* AddPBRMaterial(PinTable* const table, const string& name, const float metallic, const float roughness, const COLORREF base)
{
   Material* const mat = new Material();
   mat->m_name = name;
   mat->m_type = Material::MaterialType::PBR;
   mat->m_fMetallic = metallic;
   mat->m_fRoughness = roughness;
   mat->m_fOcclusion = 1.f;
   mat->m_cBase = base;
   table->AddMaterial(mat);
   return mat;
}

void AddSphere(PinTable* const table, const string& name, const string& material, const float cx, const float cy)
{
   constexpr int segments = 48, rings = 24;
   Primitive* const sphere = static_cast<Primitive*>(EditableRegistry::CreateAndInit(ItemTypeEnum::eItemPrimitive, table, 0.f, 0.f));
   REQUIRE(sphere != nullptr);
   sphere->SetName(name);
   sphere->m_d.m_use3DMesh = true;
   sphere->m_d.m_toy = true;
   sphere->m_d.m_collidable = false;
   sphere->m_d.m_staticRendering = false;
   sphere->m_d.m_vSize.Set(1.f, 1.f, 1.f);
   sphere->m_d.m_szMaterial = material;
   sphere->m_d.m_szImage.clear();
   sphere->m_mesh.m_vertices.resize((segments + 1) * (rings + 1));
   for (int r = 0; r <= rings; r++)
      for (int s = 0; s <= segments; s++)
      {
         const float theta = (float)r / (float)rings * (float)M_PI, phi = (float)s / (float)segments * (float)(2.0 * M_PI);
         Vertex3D_NoTex2& v = sphere->m_mesh.m_vertices[r * (segments + 1) + s];
         v.nx = sinf(theta) * cosf(phi);
         v.ny = sinf(theta) * sinf(phi);
         v.nz = cosf(theta);
         v.x = cx + sphereRadius * v.nx;
         v.y = cy + sphereRadius * v.ny;
         v.z = sphereZ + sphereRadius * v.nz;
         v.tu = (float)s / (float)segments;
         v.tv = (float)r / (float)rings;
      }
   sphere->m_mesh.m_indices.clear();
   for (int r = 0; r < rings; r++)
      for (int s = 0; s < segments; s++)
      {
         const unsigned int a = r * (segments + 1) + s, b = a + segments + 1;
         sphere->m_mesh.m_indices.insert(sphere->m_mesh.m_indices.end(), { a, b, a + 1, a + 1, b, b + 1 });
      }
   sphere->m_mesh.m_validBounds = false;
   table->AddPart(sphere);
   sphere->Release();
}

void AddMatrixSpheres(PinTable* const table)
{
   for (int i = 0; i < numRough; i++)
   {
      const float roughness = (float)i / (float)(numRough - 1);
      Material* const dielectric = AddPBRMaterial(table, "ConfDielectric" + std::to_string(i), 0.f, roughness, RGB(255, 255, 255));
      Material* const metal = AddPBRMaterial(table, "ConfMetal" + std::to_string(i), 1.f, roughness, RGB(255, 255, 255));
      const Vertex2D dp = MatrixSpherePos(0, i), mp = MatrixSpherePos(1, i);
      AddSphere(table, "ConfSphereD" + std::to_string(i), dielectric->m_name, dp.x, dp.y);
      AddSphere(table, "ConfSphereM" + std::to_string(i), metal->m_name, mp.x, mp.y);
   }
}

// Radiance HDR file, flat (not run length encoded) RGBE scanlines
void WriteHDREnvironment(const std::filesystem::path& path, const unsigned int width, const unsigned int height,
   const std::function<Vertex3Ds(float theta, float phi)>& radiance)
{
   std::ofstream file(path, std::ios::binary);
   REQUIRE(file.is_open());
   file << "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y " << height << " +X " << width << '\n';
   vector<uint8_t> scanline(width * 4);
   for (unsigned int y = 0; y < height; y++)
   {
      for (unsigned int x = 0; x < width; x++)
      {
         const float theta = ((float)y + 0.5f) / (float)height * (float)M_PI;
         const float phi = ((float)x + 0.5f) / (float)width * (float)(2.0 * M_PI) + (float)M_PI;
         const Vertex3Ds c = radiance(theta, phi);
         const float v = max(c.x, max(c.y, c.z));
         uint8_t* const rgbe = scanline.data() + x * 4;
         if (v < 1e-32f)
            rgbe[0] = rgbe[1] = rgbe[2] = rgbe[3] = 0;
         else
         {
            int e;
            const float scale = frexpf(v, &e) * 256.f / v;
            rgbe[0] = static_cast<uint8_t>(c.x * scale);
            rgbe[1] = static_cast<uint8_t>(c.y * scale);
            rgbe[2] = static_cast<uint8_t>(c.z * scale);
            rgbe[3] = static_cast<uint8_t>(e + 128);
         }
      }
      if (scanline[0] == 2 && scanline[1] == 2)
         scanline[0] = 3;
      file.write(reinterpret_cast<const char*>(scanline.data()), static_cast<std::streamsize>(scanline.size()));
   }
   file.close();
   REQUIRE(!file.fail());
}

std::filesystem::path WriteFurnaceEnvironment()
{
   const std::filesystem::path path = GetTestTmpDir() / "pbr-conf-furnace.hdr"s;
   WriteHDREnvironment(path, 64, 32, [](float, float) { return Vertex3Ds(1.f, 1.f, 1.f); });
   return path;
}

// A sky with bright vertical stripes of increasing width and a sun, like the legacy envmap render test
std::filesystem::path WriteStripedEnvironment()
{
   const std::filesystem::path path = GetTestTmpDir() / "pbr-conf-striped.hdr"s;
   WriteHDREnvironment(path, 512, 256,
      [](const float theta, const float phi)
      {
         const Vertex3Ds dir(sinf(theta) * cosf(phi), sinf(theta) * sinf(phi), cosf(theta));
         const float thetaDeg = theta * (float)(180.0 / M_PI), phiDeg = phi * (float)(180.0 / M_PI);
         const Vertex3Ds sunDir(sinf(0.7f) * cosf(2.2f), sinf(0.7f) * sinf(2.2f), cosf(0.7f));
         if (dir.Dot(sunDir) > cosf(4.f * (float)(M_PI / 180.0)))
            return Vertex3Ds(60.f, 55.f, 45.f);
         if (thetaDeg < 90.f)
         {
            if (thetaDeg > 15.f && thetaDeg < 80.f)
            {
               const float p = fmodf(phiDeg + 720.f, 360.f);
               const int k = (int)(p / 30.f);
               if (p - (float)k * 30.f < 1.f + 0.6f * (float)k)
                  return Vertex3Ds(4.f, 4.f, 4.f);
            }
            return Vertex3Ds(0.04f, 0.07f, 0.15f) * (0.5f + dir.z);
         }
         return Vertex3Ds(0.05f, 0.05f, 0.2f);
      });
   return path;
}

struct MatrixCapture
{
   std::shared_ptr<BaseTexture> image;
   float center[2][numRough][2]; // Screen position of the sphere centers (dielectric, metal), normalized
   float radius[2][numRough]; // Screen radius, normalized to the image width
};

// Builds the matrix table with the given environment, plays it with the given shading mask and captures a screenshot
MatrixCapture CaptureMatrix(const string& screenshot, const std::filesystem::path& envPath, const unsigned int shadingMask)
{
   ResetVPX();
#ifdef ENABLE_BGFX
   if (!s_backend.empty())
      g_settingsService.GetAppSettings().SetPlayer_GfxBackend(s_backend, false);
#endif
   CComObject<PinTable>* table;
   CComObject<PinTable>::CreateInstance(&table);
   table->AddRef();
   TestFileFeedback feedback;
   REQUIRE(SUCCEEDED(table->LoadGameFromFilename(GetAssetPath() / "test000-default-table.vpx"s, feedback)));

   REQUIRE(table->ImportImage(envPath, "ConfEnv"s) != nullptr);
   table->m_envImage = "ConfEnv"s;
   table->m_envEmissionScale = 1.f;
   table->m_lightEmissionScale = 0.f;
   table->m_lightAmbient = RGB(0, 0, 0);
   table->m_bloom_strength = 0.f;
   table->m_enableSSR = false; // In-shader environment specular (no deferral to the reflection chain)

   AddMatrixSpheres(table);

   struct CaptureState
   {
      std::filesystem::path path;
      unsigned int mask;
      bool captureRequested;
      MatrixCapture* capture;
   };
   MatrixCapture capture {};
   CaptureState state = { GetAssetPath() / screenshot, shadingMask, false, &capture };
   msgpi_msg_callback onPrepareFrame = [](const unsigned int msgId, void* context, void* msgData)
   {
      CaptureState* const state = static_cast<CaptureState*>(context);
      g_pplayer->m_renderer->m_renderDevice->m_pbrShadingMask = state->mask;
      if (state->captureRequested || g_pplayer->m_overall_frames < 60)
         return;
      if (g_pplayer->m_renderer->IsTemporalAccumulationInProgress() && g_pplayer->m_overall_frames < 512)
         return;
      state->captureRequested = true;
      const Matrix3D& mvp = g_pplayer->m_renderer->GetMVP().GetModelViewProj(0);
      for (int row = 0; row < 2; row++)
         for (int i = 0; i < numRough; i++)
         {
            const Vertex2D pos = MatrixSpherePos(row, i);
            const Vertex3Ds c = mvp * Vertex3Ds(pos.x, pos.y, sphereZ);
            const Vertex3Ds e = mvp * Vertex3Ds(pos.x + sphereRadius, pos.y, sphereZ);
            state->capture->center[row][i][0] = 0.5f + 0.5f * c.x;
            state->capture->center[row][i][1] = 0.5f - 0.5f * c.y;
            state->capture->radius[row][i] = 0.5f * fabsf(e.x - c.x);
         }
      g_pplayer->m_renderer->m_renderDevice->CaptureScreenshot({ g_pplayer->m_playfieldWnd }, {}, { state->path },
         [](bool success) { g_pplayer->SetCloseState(Player::CS_STOP_PLAY); });
   };
   LoadProgress loadProgress;
   auto player = std::make_unique<Player>(table, Player::PlayMode::Play, loadProgress);
   const unsigned int msgId = player->m_pluginManager.GetMsgAPI().GetMsgID(VPXPI_NAMESPACE, VPXPI_EVT_ON_PREPARE_FRAME);
   player->m_pluginManager.GetMsgAPI().SubscribeMsg(player->m_pluginAPI.GetVPXEndPointId(), msgId, onPrepareFrame, &state);
   player->GameLoop();
   player->m_pluginManager.GetMsgAPI().UnsubscribeMsg(msgId, onPrepareFrame, &state);
   player->m_pluginManager.GetMsgAPI().ReleaseMsgID(msgId);
   player = nullptr;
   table->Release();
   ResetVPX();
   REQUIRE(state.captureRequested);

   capture.image = BaseTexture::CreateFromFile(GetAssetPath() / screenshot);
   REQUIRE(capture.image != nullptr);
   return capture;
}

// Mean and standard deviation of the sRGB luminance over the ring between rInner and rOuter (fractions of the sphere radius)
std::pair<double, double> SphereLuminance(const MatrixCapture& capture, const float center[2], const float radius, const float rInner, const float rOuter)
{
   const BaseTexture& image = *capture.image;
   REQUIRE((image.m_format == BaseTexture::SRGB || image.m_format == BaseTexture::SRGBA));
   const unsigned int bpp = image.pitch() / image.width();
   const float w = (float)image.width(), h = (float)image.height();
   const float cx = center[0] * w, cy = center[1] * h, r0 = rInner * radius * w, r1 = rOuter * radius * w;
   REQUIRE(radius * w > 10.f);
   double sum = 0., sum2 = 0.;
   size_t n = 0;
   for (int y = max(0, (int)(cy - r1)); y < min((int)h, (int)(cy + r1) + 1); y++)
      for (int x = max(0, (int)(cx - r1)); x < min((int)w, (int)(cx + r1) + 1); x++)
      {
         const float d2 = ((float)x - cx) * ((float)x - cx) + ((float)y - cy) * ((float)y - cy);
         if (d2 > r1 * r1 || d2 < r0 * r0)
            continue;
         const uint8_t* const texel = static_cast<const uint8_t*>(image.datac()) + y * image.pitch() + x * bpp;
         const double l = 0.2126 * texel[0] + 0.7152 * texel[1] + 0.0722 * texel[2];
         sum += l;
         sum2 += l * l;
         n++;
      }
   REQUIRE(n > 50);
   const double mean = sum / (double)n;
   return { mean, sqrt(max(0., sum2 / (double)n - mean * mean)) };
}

double ImageMeanLuminance(const MatrixCapture& capture)
{
   const BaseTexture& image = *capture.image;
   const unsigned int bpp = image.pitch() / image.width();
   double sum = 0.;
   for (unsigned int y = 0; y < image.height(); y += 4)
      for (unsigned int x = 0; x < image.width(); x += 4)
      {
         const uint8_t* const texel = static_cast<const uint8_t*>(image.datac()) + y * image.pitch() + x * bpp;
         sum += 0.2126 * texel[0] + 0.7152 * texel[1] + 0.0722 * texel[2];
      }
   return sum / ((image.width() / 4.) * (image.height() / 4.));
}

constexpr unsigned int maskDirectDiffuse = 1, maskDirectSpecular = 2, maskIBLDiffuse = 4, maskIBLSpecular = 8, maskEmission = 16, maskAll = 31;

void CheckFurnace()
{
   const MatrixCapture capture = CaptureMatrix("pbr-conf-furnace.webp"s, WriteFurnaceEnvironment(), maskAll);
   MESSAGE("White furnace (mean / contrast over the inner 60%):");
   double dielectricMean[numRough], metalMean[numRough];
   for (int row = 0; row < 2; row++)
   {
      string line;
      for (int i = 0; i < numRough; i++)
      {
         const auto mc = SphereLuminance(capture, capture.center[row][i], capture.radius[row][i], 0.f, 0.6f);
         (row == 0 ? dielectricMean : metalMean)[i] = mc.first;
         const double flatness = mc.second / max(mc.first, 1.);
         line += " r" + std::to_string(i) + "=" + std::to_string(mc.first) + "+-" + std::to_string(mc.second);
         // Flatness: the furnace response must not vary over the sphere. Baseline tolerance, tightened by the BRDF steps.
         CHECK(flatness < 0.5);
      }
      MESSAGE((row == 0 ? "  dielectric:" : "  metal:"), line);
   }
   // Roughness independence: a uniform environment convolves to itself whatever the lobe, so all roughnesses must match
   for (int row = 0; row < 2; row++)
   {
      const double* means = row == 0 ? dielectricMean : metalMean;
      double m0 = means[0];
      for (int i = 1; i < numRough; i++)
         CHECK(means[i] == doctest::Approx(m0).epsilon(0.35));
   }
   // The white metal is a perfect mirror everywhere, the white dielectric sums diffuse and specular to the same white
   for (int i = 0; i < numRough; i++)
      CHECK(dielectricMean[i] == doctest::Approx(metalMean[i]).epsilon(0.35));
}

void CheckStripedMatrix()
{
   const MatrixCapture capture = CaptureMatrix("pbr-conf-matrix.webp"s, WriteStripedEnvironment(), maskAll);
   MESSAGE("Striped environment matrix (mean / contrast over the inner 80%):");
   for (int row = 0; row < 2; row++)
   {
      double contrast[numRough];
      string line;
      for (int i = 0; i < numRough; i++)
      {
         const auto mc = SphereLuminance(capture, capture.center[row][i], capture.radius[row][i], 0.f, 0.8f);
         contrast[i] = mc.second;
         line += " r" + std::to_string(i) + "=" + std::to_string(mc.first) + "+-" + std::to_string(mc.second);
      }
      MESSAGE((row == 0 ? "  dielectric:" : "  metal:"), line);
      if (row == 1)
         // The metal contrast must sharpen steadily as roughness decreases (i = 0 is the mirror)
         for (int i = 1; i < numRough; i++)
            CHECK(contrast[i - 1] >= contrast[i] * 0.9);
   }
}

void CheckIsolation()
{
   // No direct light in the matrix scene: the direct-only evaluation must be black, the IBL-only one unchanged
   const std::filesystem::path env = WriteStripedEnvironment();
   const MatrixCapture directOnly = CaptureMatrix("pbr-conf-iso-direct.webp"s, env, maskDirectDiffuse | maskDirectSpecular);
   const double directMean = ImageMeanLuminance(directOnly);
   MESSAGE("Direct-only mean luminance without any direct light: ", directMean);
   CHECK(directMean < 2.0);

   const MatrixCapture iblOnly = CaptureMatrix("pbr-conf-iso-ibl.webp"s, env, maskIBLDiffuse | maskIBLSpecular);
   const MatrixCapture full = CaptureMatrix("pbr-conf-iso-full.webp"s, env, maskAll);
   for (int row = 0; row < 2; row++)
      for (int i = 0; i < numRough; i++)
      {
         const double a = SphereLuminance(iblOnly, iblOnly.center[row][i], iblOnly.radius[row][i], 0.f, 0.6f).first;
         const double b = SphereLuminance(full, full.center[row][i], full.radius[row][i], 0.f, 0.6f).first;
         CHECK(a == doctest::Approx(b).epsilon(0.05));
      }

   const MatrixCapture emissionOnly = CaptureMatrix("pbr-conf-iso-emission.webp"s, env, maskEmission);
   const double emissionMean = ImageMeanLuminance(emissionOnly);
   MESSAGE("Emission-only mean luminance without any emission: ", emissionMean);
   CHECK(emissionMean < 2.0);
}
}

TEST_CASE("PBR conformance renders [render]")
{
   SUBCASE("white furnace") { CheckFurnace(); }
   SUBCASE("striped environment matrix") { CheckStripedMatrix(); }
   SUBCASE("shading term isolation") { CheckIsolation(); }
}
