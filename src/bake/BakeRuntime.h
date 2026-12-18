// license:GPLv3+

#pragma once

#include "bake/BakeEnvironmentAO.h"

class PinTable;
class RenderDevice;
class MeshBuffer;
class Sampler;

namespace progschj
{
class ThreadPool;
}

// Progressive runtime owner for the generic bake pipeline. Extraction is performed once on the
// game thread while UV generation, rasterization, BVH construction, sampling and denoising run
// on a small private worker pool against immutable copied scene data.
class BakeRuntime final
{
public:
   enum class State
   {
      Idle,
      Debounce,
      Preparing,
      Baking,
      Complete,
      Error,
   };

   enum class OverlayMode
   {
      None,
      UV,
      AO,
      BentNormal,
   };

   struct Status
   {
      State state = State::Idle;
      float progress = 0.f;
      uint32_t width = 0;
      uint32_t height = 0;
      float utilization = 0.f;
      uint64_t receiverTexels = 0;
      uint64_t emittedRays = 0;
      double extractionSeconds = 0.0;
      double prepareSeconds = 0.0;
      double bakeSeconds = 0.0;
      float minAO = 1.f;
      float meanAO = 1.f;
      float maxAO = 1.f;
      string error;
   };

   explicit BakeRuntime(RenderDevice *renderDevice);
   ~BakeRuntime();

   BakeRuntime(const BakeRuntime &) = delete;
   BakeRuntime &operator=(const BakeRuntime &) = delete;

   void Invalidate(); // Static scene content changed: cancel the current generation and restart lazily
   void Reset(); // Table/session changed: cancel and release all bake data
   void Update(PinTable *table, bool requested);
   void Render(RenderDevice *renderDevice, OverlayMode mode, float aoScale);
   bool RenderDataPrepass(RenderDevice *renderDevice);

   Status GetStatus() const;
   bool HasMesh() const { return m_meshBuffer != nullptr; }
   std::shared_ptr<Sampler> GetAOSampler() const { return m_aoSampler; }
   std::shared_ptr<Sampler> GetUvSampler() const { return m_uvSampler; }

   // Opaque implementation data shared with the runtime's internal worker helpers.
   struct PreparedData;
   struct BakeWork;

private:
   void BeginPrepare(PinTable *table);
   void PublishPreparedData();
   void StartBake();
   void UpdatePreview(bool force);
   void PublishCompletedBake();

   RenderDevice *const m_renderDevice;
   std::unique_ptr<progschj::ThreadPool> m_pool;

   State m_state = State::Idle;
   std::shared_ptr<std::atomic<bool>> m_cancel;
   std::shared_ptr<PreparedData> m_prepared;
   std::shared_ptr<BakeWork> m_work;

   std::shared_ptr<MeshBuffer> m_meshBuffer;
   std::shared_ptr<Sampler> m_aoSampler;
   std::shared_ptr<Sampler> m_uvSampler;

   std::chrono::steady_clock::time_point m_stateStart = std::chrono::steady_clock::now();
   std::chrono::steady_clock::time_point m_bakeStart;
   std::chrono::steady_clock::time_point m_lastPreview = std::chrono::steady_clock::time_point::min();
   bool m_finalPublished = false;

   mutable std::mutex m_statusMutex;
   Status m_status;
};
