// license:GPLv3+

#include "core/stdafx.h"
#include "../vpx-test.h"

#include "core/VPApp.h"

#include "parts/light.h"
#include "parts/pintable.h"
#include "renderer/Renderer.h"
#include "renderer/RenderDevice.h"
#include "bake/BakeRuntime.h"

#include "doctest.h"

// Validation harness for the GPU bake engine: plays the default table with baked AO once per
// engine (CPU reference, then GPU compute), verifies that startup publishing already completed
// when gameplay frames begin, captures after static-prerender settling, and compares the converged
// renders statistically. The engines are expected to match visually but not bitwise (GPU sampling
// uses a different hash sequence), so the comparison tolerance is looser than the fixed-reference
// bitmap tests.

namespace
{

void CaptureBakedRender(
   const string &tablePath, const string &screenshotPath, const int bakeEngine, const unsigned int maxWaitFrames, const InfoMode infoMode = IF_FPS, const bool raisePbrLights = false)
{
   struct CaptureState
   {
      std::filesystem::path tmpScreenshotPath;
      bool done;
      bool captureRequested;
      int bakeSettleFrame = -1;
      int finalBakeState = -1;
      int finalBakedLightCount = -1;
      int finalInspectionLightNames = 0;
      bool finalAssignmentPreviewReady = false;
      int finalMatchedBakeLights = 0;
      uint64_t finalDirectLightRays = 0;
      uint64_t finalBakedLightTexels = 0;
      int lastLoggedState = -1;
      int engine = 0;
      unsigned int waitFrames = 0;
   } state = { GetAssetPath() / screenshotPath, false, false };
   state.engine = bakeEngine;
   state.waitFrames = maxWaitFrames;
   msgpi_msg_callback onPrepareFrame = [](const unsigned int msgId, void *context, void *msgData)
   {
      CaptureState *state = reinterpret_cast<CaptureState *>(context);
      if (state->captureRequested)
         return;
      BakeRuntime *bakeRuntime = g_pplayer->m_renderer->GetBakeRuntime();
      if (bakeRuntime == nullptr)
         return;
      const BakeRuntime::Status status = bakeRuntime->GetStatus();
      // Wait for the bake to complete (or fail), with a generous frame cap to bound the wait.
      // Once the bake is published, the static prerender must re-accumulate with the bake-aware
      // meshes before capturing, so give it additional settling frames.
      const bool bakeSettled = status.state == BakeRuntime::State::Complete || status.state == BakeRuntime::State::Error;
      if (static_cast<int>(status.state) != state->lastLoggedState)
      {
         state->lastLoggedState = static_cast<int>(status.state);
         fprintf(stderr, "BAKESTAT engine=%d state=%d progress=%f frame=%u\n", state->engine, static_cast<int>(status.state), status.progress, g_pplayer->m_overall_frames);
         fflush(stderr);
      }
      if (!bakeSettled && g_pplayer->m_overall_frames < state->waitFrames)
         return;
      // Once the bake is published, the static prerender must re-accumulate through the
      // bake-aware meshes: give it a fixed number of settling frames after first completion.
      if (state->bakeSettleFrame < 0 && bakeSettled)
      {
         state->bakeSettleFrame = static_cast<int>(g_pplayer->m_overall_frames);
         state->finalBakeState = static_cast<int>(status.state);
         state->finalBakedLightCount = static_cast<int>(status.bakedLightCount);
         state->finalInspectionLightNames = static_cast<int>(status.bakedLightNames->size());
         state->finalAssignmentPreviewReady = bakeRuntime->GetLightAssignmentSampler() != nullptr;
         state->finalDirectLightRays = status.directLightRays;
         state->finalBakedLightTexels = status.bakedLightTexels;
         for (IEditable *part : g_pplayer->m_ptable->GetParts())
         {
            if (part->GetItemType() != eItemLight)
               continue;
            Light *const light = static_cast<Light *>(part);
            const Matrix3D spaceTransform = g_pplayer->m_ptable->GetSceneLayout().GetSpaceToPlayfieldTransform(light->GetReferenceSpace()).m_transform;
            const Vertex3Ds pos = spaceTransform * Vertex3Ds(light->m_d.m_vCenter.x, light->m_d.m_vCenter.y, light->GetCurrentHeight());
            if (bakeRuntime->GetBakeLightIndex(light, &pos) >= 0)
               state->finalMatchedBakeLights++;
         }
      }
      if (state->bakeSettleFrame >= 0 && g_pplayer->m_overall_frames < static_cast<unsigned int>(state->bakeSettleFrame) + 250)
         return;
      if (g_pplayer->m_renderer->IsTemporalAccumulationInProgress())
      {
         if (g_pplayer->m_overall_frames < 1024)
            return;
         MESSAGE("Timed out waiting for static prerender accumulation");
      }
      if (status.state == BakeRuntime::State::Error)
         MESSAGE("Bake failed: ", status.error);
      state->captureRequested = true;
      g_pplayer->m_renderer->m_renderDevice->CaptureScreenshot({ g_pplayer->m_playfieldWnd }, {}, { state->tmpScreenshotPath },
         [state](bool success)
         {
            g_pplayer->SetCloseState(Player::CS_STOP_PLAY);
            state->done = true;
         });
   };

   CComObject<PinTable> *table;
   CComObject<PinTable>::CreateInstance(&table);
   table->AddRef();
   TestFileFeedback feedback;
   const HRESULT hr = table->LoadGameFromFilename(GetAssetPath() / tablePath, feedback);
   CHECK(SUCCEEDED(hr));
   if (raisePbrLights)
      for (IEditable *part : table->GetParts())
         if (part->GetItemType() == eItemLight && static_cast<Light *>(part)->m_d.m_type == LightType::PBR)
            static_cast<Light *>(part)->m_d.m_height = 75.f; // above the table's horizontal plastic sheets
   // Baked AO is encoded as (DisableAO=true, DynamicAO=true), see AOMode.h
   table->GetSettings().SetPlayer_DisableAO(true, false);
   table->GetSettings().SetPlayer_DynamicAO(true, false);
   g_settingsService.GetAppSettings().SetPlayer_BakeAOEngine(bakeEngine, false);
   g_settingsService.GetAppSettings().SetPlayer_GfxBackend("Direct3D11"s, false);
   LoadProgress loadProgress;
   auto player = std::make_unique<Player>(table, Player::PlayMode::Play, loadProgress);
   player->m_infoMode = infoMode;
   player->m_infoBakeLightIndex = 0;
   const unsigned int onPrepareFrameMsgId = player->m_pluginManager.GetMsgAPI().GetMsgID(VPXPI_NAMESPACE, VPXPI_EVT_ON_PREPARE_FRAME);
   player->m_pluginManager.GetMsgAPI().SubscribeMsg(player->m_pluginAPI.GetVPXEndPointId(), onPrepareFrameMsgId, onPrepareFrame, &state);
   player->GameLoop();
   player->m_pluginManager.GetMsgAPI().UnsubscribeMsg(onPrepareFrameMsgId, onPrepareFrame, &state);
   player->m_pluginManager.GetMsgAPI().ReleaseMsgID(onPrepareFrameMsgId);
   player = nullptr;
   table->Release();
   g_settingsService.GetAppSettings().SetPlayer_BakeAOEngine(0, false);
   CHECK(FileExists(GetAssetPath() / screenshotPath));
   CHECK(state.finalBakeState == static_cast<int>(BakeRuntime::State::Complete));
   CHECK(state.finalBakedLightCount > 0);
   CHECK(state.finalInspectionLightNames == state.finalBakedLightCount);
   CHECK(state.finalAssignmentPreviewReady);
   CHECK(state.finalMatchedBakeLights > 0);
   CHECK(state.finalDirectLightRays > 0);
   CHECK(state.finalBakedLightTexels > 0);
   CHECK(state.bakeSettleFrame >= 0);
   CHECK(state.bakeSettleFrame < 10); // Startup bake must already be complete when the first gameplay frames run
}

// The direct-light overlay blends grayscale visibility against a dark-blue outside-influence
// marker. Count these signatures instead of comparing a fragile reference image.
bool CheckDirectLightOverlayBitmap(const string &filePath)
{
   auto bmp = FileExists(GetAssetPath() / filePath) ? BaseTexture::CreateFromFile(GetAssetPath() / filePath) : nullptr;
   if (!bmp || bmp->width() == 0 || bmp->height() == 0 || bmp->pitch() < bmp->width() * 3)
   {
      MESSAGE("Overlay bitmap missing or unsupported");
      return false;
   }
   const uint8_t *const data = reinterpret_cast<const uint8_t *>(bmp->datac());
   const unsigned int stride = bmp->pitch() / bmp->width();
   size_t blueCount = 0;
   size_t brightGrayCount = 0;
   for (unsigned int y = 0; y < bmp->height(); ++y)
   {
      const uint8_t *const row = data + static_cast<size_t>(y) * bmp->pitch();
      for (unsigned int x = 0; x < bmp->width(); ++x)
      {
         const int r = row[static_cast<size_t>(x) * stride + 0];
         const int g = row[static_cast<size_t>(x) * stride + 1];
         const int b = row[static_cast<size_t>(x) * stride + 2];
         if (b > r + 12 && b > g + 8)
            blueCount++;
         const int minChannel = min(min(r, g), b);
         const int maxChannel = max(max(r, g), b);
         if (maxChannel - minChannel < 15 && r > 140)
            brightGrayCount++;
      }
   }
   const double pixelCount = static_cast<double>(bmp->width()) * bmp->height();
   const double blueRatio = static_cast<double>(blueCount) / pixelCount;
   const double brightGrayRatio = static_cast<double>(brightGrayCount) / pixelCount;
   MESSAGE("Overlay comparison: blueRatio=", blueRatio, " brightGrayRatio=", brightGrayRatio);
   return blueRatio > 0.05 && brightGrayRatio > 0.002;
}

// Spectral visibility uses the same overlay encoding as the scalar mode, except transmitted plastic
// light is chromatic. Require green-dominant pixels so the dark-blue outside-influence marker cannot
// satisfy the chromaticity test by itself.
bool CheckSpectralDirectLightOverlayBitmap(const string &filePath)
{
   auto bmp = FileExists(GetAssetPath() / filePath) ? BaseTexture::CreateFromFile(GetAssetPath() / filePath) : nullptr;
   if (!bmp || bmp->width() == 0 || bmp->height() == 0 || bmp->pitch() < bmp->width() * 3)
   {
      MESSAGE("Spectral overlay bitmap missing or unsupported");
      return false;
   }
   const uint8_t *const data = reinterpret_cast<const uint8_t *>(bmp->datac());
   const unsigned int stride = bmp->pitch() / bmp->width();
   size_t chromaticCount = 0;
   for (unsigned int y = 0; y < bmp->height(); ++y)
   {
      const uint8_t *const row = data + static_cast<size_t>(y) * bmp->pitch();
      for (unsigned int x = 0; x < bmp->width(); ++x)
      {
         const int r = row[static_cast<size_t>(x) * stride + 0];
         const int g = row[static_cast<size_t>(x) * stride + 1];
         const int b = row[static_cast<size_t>(x) * stride + 2];
         if (g > 40 && g > r + 25 && g > b + 8)
            chromaticCount++;
      }
   }
   const double chromaticRatio = static_cast<double>(chromaticCount) / (static_cast<double>(bmp->width()) * bmp->height());
   MESSAGE("Spectral overlay comparison: chromaticRatio=", chromaticRatio);
   return chromaticRatio > 0.001;
}

// Looser variant of CheckMatchingBitmaps for cross-engine comparison: per-texel sampling noise
// makes small differences expected; what matters is the absence of spatially coherent error.
bool CheckSimilarBitmaps(const string &filePath1, const string &filePath2)
{
   auto bmp1 = FileExists(GetAssetPath() / filePath1) ? BaseTexture::CreateFromFile(GetAssetPath() / filePath1) : nullptr;
   auto bmp2 = FileExists(GetAssetPath() / filePath2) ? BaseTexture::CreateFromFile(GetAssetPath() / filePath2) : nullptr;
   if (!bmp1 || !bmp2 || bmp1->width() != bmp2->width() || bmp1->height() != bmp2->height())
   {
      MESSAGE("Bitmaps missing or size mismatch");
      return false;
   }
   const uint8_t *const data1 = reinterpret_cast<const uint8_t *>(bmp1->datac());
   const uint8_t *const data2 = reinterpret_cast<const uint8_t *>(bmp2->datac());
   const size_t dataSize = bmp1->height() * bmp1->pitch();
   uint64_t sum = 0;
   size_t largeDiffCount = 0;
   for (size_t i = 0; i < dataSize; ++i)
   {
      const int dif = data1[i] > data2[i] ? data1[i] - data2[i] : data2[i] - data1[i];
      sum += dif;
      if (dif > 32)
         largeDiffCount++;
   }
   const double meanDiff = static_cast<double>(sum) / static_cast<double>(dataSize);
   const double largeDiffRatio = static_cast<double>(largeDiffCount) / static_cast<double>(dataSize);
   MESSAGE("Engine comparison: meanAbsDiff=", meanDiff, " largeDiffRatio=", largeDiffRatio);
   return meanDiff < 4.0 && largeDiffRatio < 0.02;
}

} // namespace

TEST_CASE("Baked AO GPU engine smoke [render]")
{
   // Fast end-to-end validation of the GPU compute bake: forced GPU engine on the default table,
   // the bake must reach the Complete state and produce a render.
   ResetVPX();
   CaptureBakedRender("test000-default-table.vpx"s, "testbake-gpu.webp"s, 2, 7200);
   ResetVPX();
}


TEST_CASE("Baked direct-light inspection overlay smoke [render]")
{
   // Exercise the inspection overlay technique end to end: the bake must complete and the
   // per-light visibility overlay must render without falling back to the normal material path.
   ResetVPX();
   CaptureBakedRender("test000-default-table.vpx"s, "testbake-direct-light.webp"s, 2, 7200, IF_BAKE_DIRECT_LIGHT);
   CHECK(CheckDirectLightOverlayBitmap("testbake-direct-light.webp"s));
   ResetVPX();
}

TEST_CASE("Baked spectral direct-light overlay smoke [render]")
{
   // Move the table's PBR bulbs above their horizontal cyan plastics. Downward rays then cross the
   // transmissive sheets, so the direct-light overlay must contain chromatic spectral visibility.
   ResetVPX();
   CaptureBakedRender("test000-default-table.vpx"s, "testbake-direct-spectral.webp"s, 2, 7200, IF_BAKE_DIRECT_LIGHT, true);
   CHECK(CheckSpectralDirectLightOverlayBitmap("testbake-direct-spectral.webp"s));
   ResetVPX();
}

TEST_CASE("Baked AO live-copy switch startup bake [render]")
{
   // In-place switches between a base table and its live copy skip texture preparation. Baked AO must
   // still open the startup loading path and finish its initial bake before the first frame of the new session.
   ResetVPX();

   CComObject<PinTable> *table;
   CComObject<PinTable>::CreateInstance(&table);
   table->AddRef();
   TestFileFeedback feedback;
   CHECK(SUCCEEDED(table->LoadGameFromFilename(GetAssetPath() / "test000-default-table.vpx", feedback)));

   PinTable *const liveTable = table->CopyForPlay(); // Initial reference owned by this test
   liveTable->GetSettings().SetPlayer_DisableAO(true, false);
   liveTable->GetSettings().SetPlayer_DynamicAO(true, false); // Baked mode, see AOMode.h
   g_settingsService.GetAppSettings().SetPlayer_BakeAOEngine(2, false);
   g_settingsService.GetAppSettings().SetPlayer_GfxBackend("Direct3D11"s, false);

   struct SwitchState
   {
      PinTable *liveTable;
      int phase = 0;
      int firstBakeState = -1;
   } state { liveTable };

   msgpi_msg_callback onPrepareFrame = [](const unsigned int msgId, void *context, void *msgData)
   {
      SwitchState *state = reinterpret_cast<SwitchState *>(context);
      Player *const player = g_pplayer;
      if (player->m_overall_frames > 1000)
      {
         MESSAGE("Timed out waiting for the live-copy table switch");
         player->SetCloseState(Player::CS_STOP_PLAY);
         state->phase = 2;
         return;
      }

      if (state->phase == 0)
      {
         if (player->m_overall_frames < 30)
            return;
         state->liveTable->AddRef(); // Reference adopted by the in-place session switch
         player->RequestSessionRestart(state->liveTable, Player::PlayMode::Play, Player::VROverride::Auto, false, nullptr);
         state->phase = 1;
         return;
      }

      if (state->phase == 1 && player->m_ptable == state->liveTable)
      {
         BakeRuntime *const bakeRuntime = player->m_renderer->GetBakeRuntime();
         state->firstBakeState = bakeRuntime != nullptr ? static_cast<int>(bakeRuntime->GetStatus().state) : -1;
         state->phase = 2;
         player->SetCloseState(Player::CS_STOP_PLAY);
      }
   };

   LoadProgress loadProgress;
   auto player = std::make_unique<Player>(table, Player::PlayMode::Play, loadProgress);
   const unsigned int onPrepareFrameMsgId = player->m_pluginManager.GetMsgAPI().GetMsgID(VPXPI_NAMESPACE, VPXPI_EVT_ON_PREPARE_FRAME);
   player->m_pluginManager.GetMsgAPI().SubscribeMsg(player->m_pluginAPI.GetVPXEndPointId(), onPrepareFrameMsgId, onPrepareFrame, &state);
   player->GameLoop();
   player->m_pluginManager.GetMsgAPI().UnsubscribeMsg(onPrepareFrameMsgId, onPrepareFrame, &state);
   player->m_pluginManager.GetMsgAPI().ReleaseMsgID(onPrepareFrameMsgId);
   player = nullptr;

   CHECK(state.phase == 2);
   CHECK(state.firstBakeState == static_cast<int>(BakeRuntime::State::Complete));

   liveTable->Release();
   table->Release();
   g_settingsService.GetAppSettings().SetPlayer_BakeAOEngine(0, false);
   ResetVPX();
}

TEST_CASE("Baked AO GPU engine validation [render]")
{
   ResetVPX();
   // Bake with the CPU reference engine, then the GPU compute engine, compare the converged renders.
   CaptureBakedRender("test000-default-table.vpx"s, "testbake-cpu.webp"s, 1, 36000);
   ResetVPX();
   CaptureBakedRender("test000-default-table.vpx"s, "testbake-gpu.webp"s, 2, 7200);
   CHECK(CheckSimilarBitmaps("testbake-cpu.webp"s, "testbake-gpu.webp"s));
   ResetVPX();
}
