// license:GPLv3+

#pragma once

#include "bake/BakeGpuScene.h"

class RenderDevice;

#if defined(ENABLE_BGFX)

// GPU execution engine of the environment-AO bake (BGFX compute). Driven from the logic
// thread through a small shared-state object; every bgfx operation is performed on the
// render thread inside RenderDevice's render-thread job queue, chained so that one sample
// chunk is dispatched per submitted frame (spreading the GPU cost and making cancellation
// responsive). The encoded RGBA8 result is read back asynchronously and post-processed on
// the CPU exactly like the CPU engine's output (denoise/dilation/publish are shared).
//
// Threading contract:
// - the logic thread constructs the state, fills in the immutable input, then calls Start()
// - afterward it only reads the atomics and, once readbackReady is set, the readback data
// - the render thread jobs mutate everything else; handles are created/destroyed there only
class BakeGpuBake final
{
public:
   struct State
   {
      // Immutable input (filled before Start)
      BakeGpuSceneData scene;
      uint32_t width = 0;
      uint32_t height = 0;
      uint32_t totalSamples = 0;
      uint32_t samplesPerChunk = 8;
      float surfaceBias = 0.5f;
      float maxDistance = 2000.f;
      std::shared_ptr<std::atomic<bool>> cancel;

      // Progress/output (atomics unless noted)
      std::atomic<bool> resourcesReady { false };
      std::atomic<int> chunksDispatched { 0 };
      std::atomic<bool> readbackReady { false };
      std::atomic<bool> failed { false };
      std::atomic<bool> cleanupDone { false };
      vector<uint8_t> readbackData; // sized before start; valid once readbackReady is set
      bool readbackBottomUp = false; // GL backends return texture rows bottom-up (filled at Start)
      string error; // write-once, guarded by failed being set before the write is read

      // Render-thread-only execution state
      bgfx::VertexBufferHandle buTexels = BGFX_INVALID_HANDLE;
      bgfx::VertexBufferHandle buVertices = BGFX_INVALID_HANDLE;
      bgfx::VertexBufferHandle buTriangles = BGFX_INVALID_HANDLE;
      bgfx::VertexBufferHandle buTriIndices = BGFX_INVALID_HANDLE;
      bgfx::VertexBufferHandle buNodes = BGFX_INVALID_HANDLE;
      bgfx::VertexBufferHandle buParts = BGFX_INVALID_HANDLE;
      bgfx::VertexBufferHandle buAlphaRects = BGFX_INVALID_HANDLE;
      bgfx::TextureHandle texAccum = BGFX_INVALID_HANDLE;
      bgfx::TextureHandle texAlpha = BGFX_INVALID_HANDLE;
      bgfx::TextureHandle texOutput = BGFX_INVALID_HANDLE;
      bgfx::TextureHandle texReadback = BGFX_INVALID_HANDLE;
      bgfx::ProgramHandle aoProgram = BGFX_INVALID_HANDLE;
      bgfx::ProgramHandle finalizeProgram = BGFX_INVALID_HANDLE;
      bgfx::UniformHandle uBakeParams0 = BGFX_INVALID_HANDLE;
      bgfx::UniformHandle uBakeParams1 = BGFX_INVALID_HANDLE;
      bgfx::UniformHandle uFinalizeParams = BGFX_INVALID_HANDLE;
      uint32_t readbackFrame = 0;
      bool readbackIssued = false;
      bool cleanupSubmitted = false;
   };

   // Compute + image format support of the active backend. Callable once the renderer is initialized.
   static bool IsSupported();

   // Enqueues the resource creation job, starting the chained per-frame dispatch sequence.
   static void Start(RenderDevice *renderDevice, const std::shared_ptr<State> &state);

   // Enqueues destruction of all GPU resources (idempotent, render-thread side). Always safe
   // to call, including after cancellation or failure; jobs in flight no-op once cancelled.
   static void Cleanup(RenderDevice *renderDevice, const std::shared_ptr<State> &state);
};

#endif
