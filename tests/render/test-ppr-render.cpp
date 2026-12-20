// license:GPLv3+

#include "core/stdafx.h"
#include "../vpx-test.h"

#include "core/VPApp.h"
#include "core/player.h"
#include "parts/pintable.h"
#include "renderer/Renderer.h"

#include "doctest.h"

#include "plugins/MsgPluginManager.h"
using namespace MsgPI;

// Regression coverage of the pixel-projected reflections (PPR): the SSR reflection-sources debug
// visualization on the default table must show PPR content (green = direct scatter or olive =
// dilation fill) on the receivers classified on the canonical planar reflectors (the side woods).
// The entry tables are produced by a compute chain (clear / depth competition / payload scatter /
// hole fill) whose image reads and writes require UAV bindings to see each other's content.
TEST_CASE("PPR entry tables feed the reflection gather [render]" * doctest::description("PPR reflection sources debug capture") * doctest::timeout(300))
#if defined(ENABLE_BGFX)
{
   ResetVPX();
   g_settingsService.GetAppSettings().SetPlayer_GfxBackend("Direct3D11"s, false);
   struct State
   {
      std::filesystem::path path;
      bool captureRequested = false;
      bool done = false;
   } state;
   state.path = GetAssetPath() / "ppr-debug-capture.png"s;
   msgpi_msg_callback onPrepareFrame = [](const unsigned int msgId, void* context, void* msgData)
   {
      State* state = reinterpret_cast<State*>(context);
      if (state->captureRequested || g_pplayer->m_overall_frames < 64)
         return;
      if (g_pplayer->m_renderer->IsTemporalAccumulationInProgress() && g_pplayer->m_overall_frames < 600)
         return;
      state->captureRequested = true;
      g_pplayer->m_renderer->m_renderDevice->CaptureScreenshot({ g_pplayer->m_playfieldWnd }, {}, { state->path },
         [state](bool success)
         {
            state->done = true;
            g_pplayer->SetCloseState(Player::CS_STOP_PLAY);
         });
   };

   CComObject<PinTable>* table;
   CComObject<PinTable>::CreateInstance(&table);
   table->AddRef();
   TestFileFeedback feedback;
   REQUIRE(SUCCEEDED(table->LoadGameFromFilename(GetAssetPath() / "test000-default-table.vpx"s, feedback)));
   LoadProgress loadProgress;
   auto player = std::make_unique<Player>(table, Player::PlayMode::Play, loadProgress);
   player->m_infoMode = IF_SSR_DEBUG;
   const unsigned int onPrepareFrameMsgId = player->m_pluginManager.GetMsgAPI().GetMsgID(VPXPI_NAMESPACE, VPXPI_EVT_ON_PREPARE_FRAME);
   player->m_pluginManager.GetMsgAPI().SubscribeMsg(player->m_pluginAPI.GetVPXEndPointId(), onPrepareFrameMsgId, onPrepareFrame, &state);
   player->GameLoop();
   player->m_pluginManager.GetMsgAPI().UnsubscribeMsg(onPrepareFrameMsgId, onPrepareFrame, &state);
   player->m_pluginManager.GetMsgAPI().ReleaseMsgID(onPrepareFrameMsgId);
   player = nullptr;
   table->Release();
   REQUIRE(state.done);
   REQUIRE(std::filesystem::exists(state.path));

   // Debug color census: green = direct pixel-projected reflection, olive = dilation fill.
   // The default table's side woods classify on the canonical wall planes, so a working chain must
   // produce a solid mass of PPR pixels (a healthy chain reaches thousands; an empty chain zero).
   auto bmp = BaseTexture::CreateFromFile(state.path);
   REQUIRE(bmp != nullptr);
   REQUIRE(bmp->pitch() >= bmp->width() * 3);
   const uint8_t* const data = reinterpret_cast<const uint8_t*>(bmp->datac());
   const unsigned int stride = bmp->pitch() / bmp->width();
   size_t pprPixels = 0;
   for (unsigned int y = 0; y < bmp->height(); y += 2)
   {
      const uint8_t* const row = data + static_cast<size_t>(y) * bmp->pitch();
      for (unsigned int x = 0; x < bmp->width(); x += 2)
      {
         const int r = row[static_cast<size_t>(x) * stride + 0];
         const int g = row[static_cast<size_t>(x) * stride + 1];
         const int b = row[static_cast<size_t>(x) * stride + 2];
         const bool green = (g > 100) && (r < 60) && (b < 60);
         const bool olive = (g > 80) && (r > 50) && (r < 170) && (b < 60) && (g > r);
         if (green || olive)
            pprPixels++;
      }
   }
   MESSAGE("PPR pixel census: ", pprPixels);
   CHECK(pprPixels > 1000);
}
#else
{
}
#endif
