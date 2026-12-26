// license:GPLv3+

#include "core/stdafx.h"
#include "bake/BakeGpuBake.h"

#if defined(ENABLE_BGFX)

#include "renderer/RenderDevice.h"
#include "shaders/bgfx_bakeao.h"

namespace
{

constexpr bgfx::ViewId kBakeViewId = 0; // views 0/1 are reserved for non-rendered compute work
constexpr uint32_t kDirectRowsPerChunk = 16;

void FailState(const std::shared_ptr<BakeGpuBake::State> &state, const string &error)
{
   if (!state->failed.load(std::memory_order_acquire))
   {
      state->error = error;
      state->failed.store(true, std::memory_order_release);
   }
}

bgfx::VertexBufferHandle CreateDataBuffer(const vector<float> &data, const char *name)
{
   bgfx::VertexLayout layout;
   layout.begin().add(bgfx::Attrib::TexCoord0, 4, bgfx::AttribType::Float).end();
   bgfx::VertexBufferHandle handle = bgfx::createVertexBuffer(bgfx::copy(data.data(), static_cast<uint32_t>(data.size() * sizeof(float))), layout, BGFX_BUFFER_COMPUTE_READ);
   bgfx::setName(handle, name);
   return handle;
}

void DestroyHandles(BakeGpuBake::State &state)
{
   // bgfx defers destruction until in-flight frames no longer reference the resources
   if (bgfx::isValid(state.buTexels))
      bgfx::destroy(state.buTexels);
   if (bgfx::isValid(state.buVertices))
      bgfx::destroy(state.buVertices);
   if (bgfx::isValid(state.buTriangles))
      bgfx::destroy(state.buTriangles);
   if (bgfx::isValid(state.buTriIndices))
      bgfx::destroy(state.buTriIndices);
   if (bgfx::isValid(state.buNodes))
      bgfx::destroy(state.buNodes);
   if (bgfx::isValid(state.buParts))
      bgfx::destroy(state.buParts);
   if (bgfx::isValid(state.buTextureRects))
      bgfx::destroy(state.buTextureRects);
   if (bgfx::isValid(state.buMaterials))
      bgfx::destroy(state.buMaterials);
   if (bgfx::isValid(state.buLights))
      bgfx::destroy(state.buLights);
   if (bgfx::isValid(state.texAccum))
      bgfx::destroy(state.texAccum);
   if (bgfx::isValid(state.texAlpha))
      bgfx::destroy(state.texAlpha);
   if (bgfx::isValid(state.texOutput))
      bgfx::destroy(state.texOutput);
   if (bgfx::isValid(state.texReadback))
      bgfx::destroy(state.texReadback);
   if (bgfx::isValid(state.texDirectIndices))
      bgfx::destroy(state.texDirectIndices);
   if (bgfx::isValid(state.texDirectVisibility))
      bgfx::destroy(state.texDirectVisibility);
   if (bgfx::isValid(state.texDirectStats))
      bgfx::destroy(state.texDirectStats);
   if (bgfx::isValid(state.texDirectIndicesReadback))
      bgfx::destroy(state.texDirectIndicesReadback);
   if (bgfx::isValid(state.texDirectVisibilityReadback))
      bgfx::destroy(state.texDirectVisibilityReadback);
   if (bgfx::isValid(state.texDirectStatsReadback))
      bgfx::destroy(state.texDirectStatsReadback);
   if (bgfx::isValid(state.aoProgram))
      bgfx::destroy(state.aoProgram);
   if (bgfx::isValid(state.finalizeProgram))
      bgfx::destroy(state.finalizeProgram);
   if (bgfx::isValid(state.directProgram))
      bgfx::destroy(state.directProgram);
   if (bgfx::isValid(state.uBakeParams0))
      bgfx::destroy(state.uBakeParams0);
   if (bgfx::isValid(state.uBakeParams1))
      bgfx::destroy(state.uBakeParams1);
   if (bgfx::isValid(state.uFinalizeParams))
      bgfx::destroy(state.uFinalizeParams);
   if (bgfx::isValid(state.uDirectParams0))
      bgfx::destroy(state.uDirectParams0);
   if (bgfx::isValid(state.uDirectParams1))
      bgfx::destroy(state.uDirectParams1);
   state.buTexels = state.buVertices = state.buTriangles = state.buTriIndices = state.buNodes = state.buParts = state.buTextureRects = state.buMaterials = state.buLights
      = BGFX_INVALID_HANDLE;
   state.texAccum = state.texAlpha = state.texOutput = state.texReadback = BGFX_INVALID_HANDLE;
   state.texDirectIndices = state.texDirectVisibility = state.texDirectStats = BGFX_INVALID_HANDLE;
   state.texDirectIndicesReadback = state.texDirectVisibilityReadback = state.texDirectStatsReadback = BGFX_INVALID_HANDLE;
   state.aoProgram = state.finalizeProgram = state.directProgram = BGFX_INVALID_HANDLE;
   state.uBakeParams0 = state.uBakeParams1 = state.uFinalizeParams = state.uDirectParams0 = state.uDirectParams1 = BGFX_INVALID_HANDLE;
   state.cleanupDone.store(true, std::memory_order_release);
}

void BindSceneBuffers(BakeGpuBake::State &state)
{
   bgfx::setBuffer(0, state.buTexels, bgfx::Access::Read);
   bgfx::setBuffer(1, state.buVertices, bgfx::Access::Read);
   bgfx::setBuffer(2, state.buTriangles, bgfx::Access::Read);
   bgfx::setBuffer(3, state.buTriIndices, bgfx::Access::Read);
   bgfx::setBuffer(4, state.buNodes, bgfx::Access::Read);
   bgfx::setBuffer(5, state.buParts, bgfx::Access::Read);
   bgfx::setBuffer(6, state.buTextureRects, bgfx::Access::Read);
   bgfx::setBuffer(7, state.buMaterials, bgfx::Access::Read);
   bgfx::setBuffer(8, state.buLights, bgfx::Access::Read);
}

// Chained per-frame execution: dispatch environment sample chunks, finalize and read back the
// environment atlas, then dispatch direct-light rows and read back their three atlases. Jobs
// run on successive submitted frames, spreading GPU cost and making cancellation responsive.
void PostChunkJob(RenderDevice *renderDevice, const std::shared_ptr<BakeGpuBake::State> &state);
void PostDirectChunkJob(RenderDevice *renderDevice, const std::shared_ptr<BakeGpuBake::State> &state);

void PostReadbackWatchJob(RenderDevice *renderDevice, const std::shared_ptr<BakeGpuBake::State> &state)
{
   if (state->cancel && state->cancel->load(std::memory_order_acquire))
   {
      BakeGpuBake::Cleanup(renderDevice, state);
      return;
   }

   const uint32_t frame = renderDevice->GetLastPresentFrameIdx();
   const bool environmentReady = state->readbackIssued && frame >= state->readbackFrame;
   const bool directNeeded = state->directLightCount != 0;
   const bool directReady = !directNeeded || (state->directReadbackIssued && frame >= state->directReadbackFrame);
   if (environmentReady)
      state->readbackReady.store(true, std::memory_order_release);
   if (directReady)
      state->directReadbackReady.store(true, std::memory_order_release);
   if (environmentReady && directReady)
   {
      BakeGpuBake::Cleanup(renderDevice, state);
      return;
   }
   renderDevice->EnqueueRenderThreadJob([renderDevice, state]() { PostReadbackWatchJob(renderDevice, state); });
}

void PostDirectFinalizeJob(RenderDevice *renderDevice, const std::shared_ptr<BakeGpuBake::State> &state)
{
   if ((state->cancel && state->cancel->load(std::memory_order_acquire)) || state->failed.load(std::memory_order_acquire))
   {
      BakeGpuBake::Cleanup(renderDevice, state);
      return;
   }

   // Blits are encoded on a separate view: within one view BGFX orders all blits before compute
   // dispatches, which would capture the outputs before they are written.
   bgfx::TextureRegion srcIndices;
   srcIndices.init(state->texDirectIndices);
   bgfx::TextureRegion dstIndices;
   dstIndices.init(state->texDirectIndicesReadback);
   bgfx::TextureRegion srcVisibility;
   srcVisibility.init(state->texDirectVisibility);
   bgfx::TextureRegion dstVisibility;
   dstVisibility.init(state->texDirectVisibilityReadback);
   bgfx::TextureRegion srcStats;
   srcStats.init(state->texDirectStats);
   bgfx::TextureRegion dstStats;
   dstStats.init(state->texDirectStatsReadback);
   bgfx::touch(kBakeViewId + 1);
   bgfx::blit(kBakeViewId + 1, dstIndices, srcIndices);
   bgfx::blit(kBakeViewId + 1, dstVisibility, srcVisibility);
   bgfx::blit(kBakeViewId + 1, dstStats, srcStats);
   const uint32_t indicesFrame = bgfx::read(dstIndices, state->directIndicesReadbackData.data());
   const uint32_t visibilityFrame = bgfx::read(dstVisibility, state->directVisibilityReadbackData.data());
   const uint32_t statsFrame = bgfx::read(dstStats, state->directStatsReadbackData.data());
   state->directReadbackFrame = max(indicesFrame, max(visibilityFrame, statsFrame));
   state->directReadbackIssued = true;
   renderDevice->EnqueueRenderThreadJob([renderDevice, state]() { PostReadbackWatchJob(renderDevice, state); });
}

void PostDirectChunkJob(RenderDevice *renderDevice, const std::shared_ptr<BakeGpuBake::State> &state)
{
   if ((state->cancel && state->cancel->load(std::memory_order_acquire)) || state->failed.load(std::memory_order_acquire))
   {
      BakeGpuBake::Cleanup(renderDevice, state);
      return;
   }
   const uint32_t firstRow = state->directRowsDispatched.load(std::memory_order_relaxed);
   if (firstRow >= state->height)
   {
      PostDirectFinalizeJob(renderDevice, state);
      return;
   }

   const uint32_t rowCount = min(kDirectRowsPerChunk, state->height - firstRow);
   const float params0[4] = { static_cast<float>(state->width), static_cast<float>(state->height), static_cast<float>(firstRow), static_cast<float>(rowCount) };
   const float params1[4] = { state->surfaceBias, static_cast<float>(state->directLightCount), 0.f, 0.f };
   bgfx::setUniform(state->uDirectParams0, params0);
   bgfx::setUniform(state->uDirectParams1, params1);
   BindSceneBuffers(*state);
   bgfx::setImage(9, state->texAlpha, 0, bgfx::Access::Read, bgfx::TextureFormat::RGBA8);
   bgfx::setImage(11, state->texDirectIndices, 0, bgfx::Access::Write, bgfx::TextureFormat::RGBA8);
   bgfx::setImage(12, state->texDirectVisibility, 0, bgfx::Access::Write, bgfx::TextureFormat::RGBA8);
   bgfx::setImage(13, state->texDirectStats, 0, bgfx::Access::Write, bgfx::TextureFormat::RGBA8);
   bgfx::dispatch(kBakeViewId, state->directProgram, (state->width + 7) / 8, (rowCount + 7) / 8);
   state->directRowsDispatched.store(firstRow + rowCount, std::memory_order_release);

   renderDevice->EnqueueRenderThreadJob([renderDevice, state]() { PostDirectChunkJob(renderDevice, state); });
}

void PostFinalizeJob(RenderDevice *renderDevice, const std::shared_ptr<BakeGpuBake::State> &state)
{
   if ((state->cancel && state->cancel->load(std::memory_order_acquire)) || state->failed.load(std::memory_order_acquire))
   {
      BakeGpuBake::Cleanup(renderDevice, state);
      return;
   }

   // Encode the accumulated environment data into RGBA8, blit to the readback texture and queue
   // the read. Submission order guarantees all chunk dispatches complete before this executes.
   const float params[4] = { static_cast<float>(state->width), static_cast<float>(state->height), static_cast<float>(state->totalSamples), 0.f };
   bgfx::setUniform(state->uFinalizeParams, params);
   bgfx::setBuffer(0, state->buTexels, bgfx::Access::Read);
   bgfx::setImage(1, state->texAccum, 0, bgfx::Access::Read, bgfx::TextureFormat::RGBA32F);
   bgfx::setImage(2, state->texOutput, 0, bgfx::Access::Write, bgfx::TextureFormat::RGBA8);
   bgfx::dispatch(kBakeViewId, state->finalizeProgram, (state->width + 7) / 8, (state->height + 7) / 8);

   // The blit must be encoded on a separate view: within one view BGFX orders all blits
   // before compute dispatches, which would capture the output before it is written.
   bgfx::TextureRegion src;
   src.init(state->texOutput);
   bgfx::TextureRegion dst;
   dst.init(state->texReadback);
   bgfx::touch(kBakeViewId + 1);
   bgfx::blit(kBakeViewId + 1, dst, src);
   state->readbackFrame = bgfx::read(dst, state->readbackData.data());
   state->readbackIssued = true;

   if (state->directLightCount != 0)
      PostDirectChunkJob(renderDevice, state);
   else
      renderDevice->EnqueueRenderThreadJob([renderDevice, state]() { PostReadbackWatchJob(renderDevice, state); });
}

void PostChunkJob(RenderDevice *renderDevice, const std::shared_ptr<BakeGpuBake::State> &state)
{
   if ((state->cancel && state->cancel->load(std::memory_order_acquire)) || state->failed.load(std::memory_order_acquire))
   {
      BakeGpuBake::Cleanup(renderDevice, state);
      return;
   }
   const int chunk = state->chunksDispatched.load(std::memory_order_relaxed);
   const int chunkCount = static_cast<int>(state->totalSamples / state->samplesPerChunk);
   if (chunk >= chunkCount)
   {
      PostFinalizeJob(renderDevice, state);
      return;
   }

   const float params0[4] = { static_cast<float>(chunk) * static_cast<float>(state->samplesPerChunk), static_cast<float>(state->totalSamples), state->maxDistance, state->surfaceBias };
   const float params1[4] = { static_cast<float>(state->width), static_cast<float>(state->height), static_cast<float>(state->samplesPerChunk), chunk == 0 ? 1.f : 0.f };
   bgfx::setUniform(state->uBakeParams0, params0);
   bgfx::setUniform(state->uBakeParams1, params1);
   BindSceneBuffers(*state);
   bgfx::setImage(9, state->texAlpha, 0, bgfx::Access::Read, bgfx::TextureFormat::RGBA8);
   bgfx::setImage(10, state->texAccum, 0, bgfx::Access::ReadWrite, bgfx::TextureFormat::RGBA32F);
   bgfx::dispatch(kBakeViewId, state->aoProgram, (state->width + 7) / 8, (state->height + 7) / 8);
   state->chunksDispatched.store(chunk + 1, std::memory_order_release);

   renderDevice->EnqueueRenderThreadJob([renderDevice, state]() { PostChunkJob(renderDevice, state); });
}

void CreateResourcesJob(RenderDevice *renderDevice, const std::shared_ptr<BakeGpuBake::State> &state)
{
   if (state->cancel && state->cancel->load(std::memory_order_acquire))
   {
      state->cleanupDone.store(true, std::memory_order_release);
      return;
   }

   static const bgfx::EmbeddedShader aoShaders[] = { BGFX_EMBEDDED_SHADER(cs_bake_ao), BGFX_EMBEDDED_SHADER_END() };
   static const bgfx::EmbeddedShader finalizeShaders[] = { BGFX_EMBEDDED_SHADER(cs_bake_finalize), BGFX_EMBEDDED_SHADER_END() };
   static const bgfx::EmbeddedShader directShaders[] = { BGFX_EMBEDDED_SHADER(cs_bake_direct), BGFX_EMBEDDED_SHADER_END() };
   const bgfx::RendererType::Enum renderer = bgfx::getRendererType();
   state->aoProgram = bgfx::createProgram(bgfx::createEmbeddedShader(aoShaders, renderer, "cs_bake_ao"), true);
   state->finalizeProgram = bgfx::createProgram(bgfx::createEmbeddedShader(finalizeShaders, renderer, "cs_bake_finalize"), true);
   state->directProgram = bgfx::createProgram(bgfx::createEmbeddedShader(directShaders, renderer, "cs_bake_direct"), true);
   state->uBakeParams0 = bgfx::createUniform("u_bakeParams0", bgfx::UniformType::Vec4);
   state->uBakeParams1 = bgfx::createUniform("u_bakeParams1", bgfx::UniformType::Vec4);
   state->uFinalizeParams = bgfx::createUniform("u_finalizeParams", bgfx::UniformType::Vec4);
   state->uDirectParams0 = bgfx::createUniform("u_directParams0", bgfx::UniformType::Vec4);
   state->uDirectParams1 = bgfx::createUniform("u_directParams1", bgfx::UniformType::Vec4);

   BakeGpuSceneData &scene = state->scene;
   state->buTexels = CreateDataBuffer(scene.texels, "BakeAO.Texels");
   state->buVertices = CreateDataBuffer(scene.vertices, "BakeAO.Vertices");
   state->buTriangles = CreateDataBuffer(scene.triangles, "BakeAO.Triangles");
   state->buTriIndices = CreateDataBuffer(scene.triIndices, "BakeAO.TriIndices");
   state->buNodes = CreateDataBuffer(scene.nodes, "BakeAO.Nodes");
   state->buParts = CreateDataBuffer(scene.parts, "BakeAO.Parts");
   state->buTextureRects = CreateDataBuffer(scene.textureRects, "BakeAO.TextureRects");
   state->buMaterials = CreateDataBuffer(scene.materials, "BakeAO.Materials");
   state->buLights = CreateDataBuffer(scene.lights, "BakeAO.Lights");

   state->texAccum = bgfx::createTexture2D(static_cast<uint16_t>(state->width), static_cast<uint16_t>(state->height), false, 1, bgfx::TextureFormat::RGBA32F, BGFX_TEXTURE_COMPUTE_WRITE);
   bgfx::setName(state->texAccum, "BakeAO.Accum");
   state->texAlpha = bgfx::createTexture2D(static_cast<uint16_t>(scene.textureAtlasWidth), static_cast<uint16_t>(scene.textureAtlasHeight), false, 1, bgfx::TextureFormat::RGBA8,
      BGFX_TEXTURE_COMPUTE_WRITE, bgfx::copy(scene.textureAtlas.data(), static_cast<uint32_t>(scene.textureAtlas.size())));
   bgfx::setName(state->texAlpha, "BakeAO.Textures");
   state->texOutput = bgfx::createTexture2D(static_cast<uint16_t>(state->width), static_cast<uint16_t>(state->height), false, 1, bgfx::TextureFormat::RGBA8, BGFX_TEXTURE_COMPUTE_WRITE);
   bgfx::setName(state->texOutput, "BakeAO.Output");
   state->texReadback = bgfx::createTexture2D(
      static_cast<uint16_t>(state->width), static_cast<uint16_t>(state->height), false, 1, bgfx::TextureFormat::RGBA8, BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK);
   bgfx::setName(state->texReadback, "BakeAO.Readback");

   if (state->directLightCount != 0)
   {
      state->texDirectIndices
         = bgfx::createTexture2D(static_cast<uint16_t>(state->width), static_cast<uint16_t>(state->height), false, 1, bgfx::TextureFormat::RGBA8, BGFX_TEXTURE_COMPUTE_WRITE);
      bgfx::setName(state->texDirectIndices, "BakeAO.DirectIndices");
      state->texDirectVisibility
         = bgfx::createTexture2D(static_cast<uint16_t>(state->width * 2), static_cast<uint16_t>(state->height * 2), false, 1, bgfx::TextureFormat::RGBA8, BGFX_TEXTURE_COMPUTE_WRITE);
      bgfx::setName(state->texDirectVisibility, "BakeAO.DirectVisibility");
      state->texDirectStats
         = bgfx::createTexture2D(static_cast<uint16_t>(state->width), static_cast<uint16_t>(state->height), false, 1, bgfx::TextureFormat::RGBA8, BGFX_TEXTURE_COMPUTE_WRITE);
      bgfx::setName(state->texDirectStats, "BakeAO.DirectStats");
      state->texDirectIndicesReadback = bgfx::createTexture2D(
         static_cast<uint16_t>(state->width), static_cast<uint16_t>(state->height), false, 1, bgfx::TextureFormat::RGBA8, BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK);
      bgfx::setName(state->texDirectIndicesReadback, "BakeAO.DirectIndicesReadback");
      state->texDirectVisibilityReadback = bgfx::createTexture2D(
         static_cast<uint16_t>(state->width * 2), static_cast<uint16_t>(state->height * 2), false, 1, bgfx::TextureFormat::RGBA8, BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK);
      bgfx::setName(state->texDirectVisibilityReadback, "BakeAO.DirectVisibilityReadback");
      state->texDirectStatsReadback = bgfx::createTexture2D(
         static_cast<uint16_t>(state->width), static_cast<uint16_t>(state->height), false, 1, bgfx::TextureFormat::RGBA8, BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK);
      bgfx::setName(state->texDirectStatsReadback, "BakeAO.DirectStatsReadback");
   }

   const bool validBase = bgfx::isValid(state->aoProgram) && bgfx::isValid(state->finalizeProgram) && bgfx::isValid(state->directProgram) && bgfx::isValid(state->buTexels)
      && bgfx::isValid(state->buVertices) && bgfx::isValid(state->buTriangles) && bgfx::isValid(state->buTriIndices) && bgfx::isValid(state->buNodes) && bgfx::isValid(state->buParts)
      && bgfx::isValid(state->buTextureRects) && bgfx::isValid(state->buMaterials) && bgfx::isValid(state->buLights) && bgfx::isValid(state->texAccum) && bgfx::isValid(state->texAlpha)
      && bgfx::isValid(state->texOutput) && bgfx::isValid(state->texReadback);
   const bool validDirect = state->directLightCount == 0
      || (bgfx::isValid(state->texDirectIndices) && bgfx::isValid(state->texDirectVisibility) && bgfx::isValid(state->texDirectStats) && bgfx::isValid(state->texDirectIndicesReadback)
         && bgfx::isValid(state->texDirectVisibilityReadback) && bgfx::isValid(state->texDirectStatsReadback));
   if (!validBase || !validDirect)
   {
      FailState(state, "Failed to create the GPU bake resources"s);
      BakeGpuBake::Cleanup(renderDevice, state);
      return;
   }

   // The texture atlas pixels are now owned by the GPU copy: release the CPU-side scene data
   scene.textureAtlas.clear();
   scene.textureAtlas.shrink_to_fit();

   state->resourcesReady.store(true, std::memory_order_release);
   PostChunkJob(renderDevice, state);
}

} // namespace

bool BakeGpuBake::IsSupported()
{
   const bgfx::Caps *caps = bgfx::getCaps();
   if ((caps->supported & BGFX_CAPS_COMPUTE) == 0)
      return false;
   if (caps->limits.maxComputeBindings <= 13) // scene buffers plus the direct-light output images
      return false;
   if ((caps->formats[bgfx::TextureFormat::RGBA32F] & BGFX_CAPS_FORMAT_TEXTURE_IMAGE_WRITE) == 0)
      return false;
   if ((caps->formats[bgfx::TextureFormat::RGBA8] & BGFX_CAPS_FORMAT_TEXTURE_IMAGE_WRITE) == 0)
      return false;
   return true;
}

void BakeGpuBake::Start(RenderDevice *renderDevice, const std::shared_ptr<State> &state)
{
   const size_t pixelCount = static_cast<size_t>(state->width) * state->height;
   state->readbackData.resize(pixelCount * 4);
   if (state->directLightCount != 0)
   {
      state->directIndicesReadbackData.resize(pixelCount * 4);
      state->directVisibilityReadbackData.resize(pixelCount * 16);
      state->directStatsReadbackData.resize(pixelCount * 4);
   }
   else
      state->directReadbackReady.store(true, std::memory_order_release);
   state->readbackBottomUp = bgfx::getCaps()->originBottomLeft;
   renderDevice->EnqueueRenderThreadJob([renderDevice, state]() { CreateResourcesJob(renderDevice, state); });
}

void BakeGpuBake::Cleanup(RenderDevice *renderDevice, const std::shared_ptr<State> &state)
{
   // DestroyHandles is idempotent (handles are reset to invalid), so duplicate cleanup
   // jobs are harmless. bgfx itself defers destruction past in-flight frame references.
   renderDevice->EnqueueRenderThreadJob([state]() { DestroyHandles(*state); });
}

#endif
