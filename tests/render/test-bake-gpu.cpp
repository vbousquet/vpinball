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
// engine (CPU reference, then GPU compute), waiting for bake completion before capturing, and
// compares the converged renders statistically. The engines are expected to match visually but
// not bitwise (GPU sampling uses a different hash sequence), so the comparison tolerance is
// looser than the fixed-reference bitmap tests.

namespace
{

void CaptureBakedRender(const string &tablePath, const string &screenshotPath, const int bakeEngine, const unsigned int maxWaitFrames)
{
   struct CaptureState
   {
      std::filesystem::path tmpScreenshotPath;
      bool done;
      bool captureRequested;
      unsigned int bakeSettleFrame = 0;
      int finalBakeState = -1;
      int finalBakedLightCount = -1;
      int finalMatchedBakeLights = 0;
      int lastLoggedState = -1;
      int engine = 0;
      unsigned int waitFrames = 0;
   } state = { GetAssetPath() / screenshotPath, false, false };
   state.engine = bakeEngine;
   state.waitFrames = maxWaitFrames;
   msgpi_msg_callback onPrepareFrame = [](const unsigned int msgId, void *context, void *msgData)
   {
      CaptureState *state = reinterpret_cast<CaptureState *>(context);
      if (state->captureRequested || g_pplayer->m_overall_frames < 25)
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
      if (state->bakeSettleFrame == 0 && bakeSettled)
      {
         state->bakeSettleFrame = g_pplayer->m_overall_frames;
         state->finalBakeState = static_cast<int>(status.state);
         state->finalBakedLightCount = static_cast<int>(status.bakedLightCount);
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
      if (state->bakeSettleFrame != 0 && g_pplayer->m_overall_frames < state->bakeSettleFrame + 250)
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
   // Baked AO is encoded as (DisableAO=true, DynamicAO=true), see AOMode.h
   table->GetSettings().SetPlayer_DisableAO(true, false);
   table->GetSettings().SetPlayer_DynamicAO(true, false);
   g_settingsService.GetAppSettings().SetPlayer_BakeAOEngine(bakeEngine, false);
   g_settingsService.GetAppSettings().SetPlayer_GfxBackend("Direct3D11"s, false);
   LoadProgress loadProgress;
   auto player = std::make_unique<Player>(table, Player::PlayMode::Play, loadProgress);
   const unsigned int onPrepareFrameMsgId = player->m_pluginManager.GetMsgAPI().GetMsgID(VPXPI_NAMESPACE, VPXPI_EVT_ON_PREPARE_FRAME);
   player->m_pluginManager.GetMsgAPI().SubscribeMsg(player->m_pluginAPI.GetVPXEndPointId(), onPrepareFrameMsgId, onPrepareFrame, &state);
   player->GameLoop();
   player->m_pluginManager.GetMsgAPI().UnsubscribeMsg(onPrepareFrameMsgId, onPrepareFrame, &state);
   player->m_pluginManager.GetMsgAPI().ReleaseMsgID(onPrepareFrameMsgId);
   player = nullptr;
   table->Release();
   g_settingsService.GetAppSettings().SetPlayer_BakeAOEngine(0, false);
   CHECK(state.finalBakeState == static_cast<int>(BakeRuntime::State::Complete));
   CHECK(state.finalBakedLightCount > 0);
   CHECK(state.finalMatchedBakeLights > 0);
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
