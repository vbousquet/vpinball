// license:GPLv3+

#include "core/stdafx.h"
#include "bake/BakeGpuBake.h"

#if defined(ENABLE_BGFX)

#include "renderer/RenderDevice.h"
#include "shaders/bgfx_bakeao.h"

namespace
{

constexpr bgfx::ViewId kBakeViewId = 0; // views 0/1 are reserved for non-rendered compute work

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
   if (bgfx::isValid(state.buAlphaRects))
      bgfx::destroy(state.buAlphaRects);
   if (bgfx::isValid(state.texAccum))
      bgfx::destroy(state.texAccum);
   if (bgfx::isValid(state.texAlpha))
      bgfx::destroy(state.texAlpha);
   if (bgfx::isValid(state.texOutput))
      bgfx::destroy(state.texOutput);
   if (bgfx::isValid(state.texReadback))
      bgfx::destroy(state.texReadback);
   if (bgfx::isValid(state.aoProgram))
      bgfx::destroy(state.aoProgram);
   if (bgfx::isValid(state.finalizeProgram))
      bgfx::destroy(state.finalizeProgram);
   if (bgfx::isValid(state.uBakeParams0))
      bgfx::destroy(state.uBakeParams0);
   if (bgfx::isValid(state.uBakeParams1))
      bgfx::destroy(state.uBakeParams1);
   if (bgfx::isValid(state.uFinalizeParams))
      bgfx::destroy(state.uFinalizeParams);
   state.buTexels = state.buVertices = state.buTriangles = state.buTriIndices = state.buNodes = state.buParts = state.buAlphaRects = BGFX_INVALID_HANDLE;
   state.texAccum = state.texAlpha = state.texOutput = state.texReadback = BGFX_INVALID_HANDLE;
   state.aoProgram = state.finalizeProgram = BGFX_INVALID_HANDLE;
   state.uBakeParams0 = state.uBakeParams1 = state.uFinalizeParams = BGFX_INVALID_HANDLE;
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
   bgfx::setBuffer(6, state.buAlphaRects, bgfx::Access::Read);
}

// Chained per-frame execution: dispatch one sample chunk, then post the follow-up job which
// runs on the next submitted frame. Once all chunks are dispatched, finalize + readback, then
// watch the frame counter until the readback data is guaranteed available.
void PostChunkJob(RenderDevice *renderDevice, const std::shared_ptr<BakeGpuBake::State> &state);

void PostReadbackWatchJob(RenderDevice *renderDevice, const std::shared_ptr<BakeGpuBake::State> &state)
{
   if (state->cancel && state->cancel->load(std::memory_order_acquire))
   {
      BakeGpuBake::Cleanup(renderDevice, state);
      return;
   }
   if (state->readbackIssued && renderDevice->GetLastPresentFrameIdx() >= state->readbackFrame)
   {
      state->readbackReady.store(true, std::memory_order_release);
      BakeGpuBake::Cleanup(renderDevice, state);
      return;
   }
   renderDevice->EnqueueRenderThreadJob([renderDevice, state]() { PostReadbackWatchJob(renderDevice, state); });
}

void PostFinalizeJob(RenderDevice *renderDevice, const std::shared_ptr<BakeGpuBake::State> &state)
{
   if ((state->cancel && state->cancel->load(std::memory_order_acquire)) || state->failed.load(std::memory_order_acquire))
   {
      BakeGpuBake::Cleanup(renderDevice, state);
      return;
   }

   // Encode the accumulated data into RGBA8, blit to the readback texture and queue the read.
   // Submission order guarantees all chunk dispatches complete before this executes.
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
   bgfx::setImage(8, state->texAccum, 0, bgfx::Access::ReadWrite, bgfx::TextureFormat::RGBA32F);
   bgfx::setImage(7, state->texAlpha, 0, bgfx::Access::Read, bgfx::TextureFormat::RGBA8);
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
   const bgfx::RendererType::Enum renderer = bgfx::getRendererType();
   state->aoProgram = bgfx::createProgram(bgfx::createEmbeddedShader(aoShaders, renderer, "cs_bake_ao"), true);
   state->finalizeProgram = bgfx::createProgram(bgfx::createEmbeddedShader(finalizeShaders, renderer, "cs_bake_finalize"), true);
   state->uBakeParams0 = bgfx::createUniform("u_bakeParams0", bgfx::UniformType::Vec4);
   state->uBakeParams1 = bgfx::createUniform("u_bakeParams1", bgfx::UniformType::Vec4);
   state->uFinalizeParams = bgfx::createUniform("u_finalizeParams", bgfx::UniformType::Vec4);

   BakeGpuSceneData &scene = state->scene;
   state->buTexels = CreateDataBuffer(scene.texels, "BakeAO.Texels");
   state->buVertices = CreateDataBuffer(scene.vertices, "BakeAO.Vertices");
   state->buTriangles = CreateDataBuffer(scene.triangles, "BakeAO.Triangles");
   state->buTriIndices = CreateDataBuffer(scene.triIndices, "BakeAO.TriIndices");
   state->buNodes = CreateDataBuffer(scene.nodes, "BakeAO.Nodes");
   state->buParts = CreateDataBuffer(scene.parts, "BakeAO.Parts");
   state->buAlphaRects = CreateDataBuffer(scene.alphaRects, "BakeAO.AlphaRects");

   state->texAccum = bgfx::createTexture2D(static_cast<uint16_t>(state->width), static_cast<uint16_t>(state->height), false, 1, bgfx::TextureFormat::RGBA32F, BGFX_TEXTURE_COMPUTE_WRITE);
   bgfx::setName(state->texAccum, "BakeAO.Accum");
   state->texAlpha = bgfx::createTexture2D(static_cast<uint16_t>(scene.alphaAtlasWidth), static_cast<uint16_t>(scene.alphaAtlasHeight), false, 1, bgfx::TextureFormat::RGBA8,
      BGFX_TEXTURE_COMPUTE_WRITE, bgfx::copy(scene.alphaAtlas.data(), static_cast<uint32_t>(scene.alphaAtlas.size())));
   bgfx::setName(state->texAlpha, "BakeAO.Alpha");
   state->texOutput = bgfx::createTexture2D(static_cast<uint16_t>(state->width), static_cast<uint16_t>(state->height), false, 1, bgfx::TextureFormat::RGBA8, BGFX_TEXTURE_COMPUTE_WRITE);
   bgfx::setName(state->texOutput, "BakeAO.Output");
   state->texReadback = bgfx::createTexture2D(
      static_cast<uint16_t>(state->width), static_cast<uint16_t>(state->height), false, 1, bgfx::TextureFormat::RGBA8, BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK);
   bgfx::setName(state->texReadback, "BakeAO.Readback");

   const bool valid = bgfx::isValid(state->aoProgram) && bgfx::isValid(state->finalizeProgram) && bgfx::isValid(state->buTexels) && bgfx::isValid(state->buVertices)
      && bgfx::isValid(state->buTriangles) && bgfx::isValid(state->buTriIndices) && bgfx::isValid(state->buNodes) && bgfx::isValid(state->buParts) && bgfx::isValid(state->buAlphaRects)
      && bgfx::isValid(state->texAccum) && bgfx::isValid(state->texAlpha) && bgfx::isValid(state->texOutput) && bgfx::isValid(state->texReadback);
   if (!valid)
   {
      FailState(state, "Failed to create the GPU bake resources"s);
      BakeGpuBake::Cleanup(renderDevice, state);
      return;
   }

   // The alpha atlas pixels are now owned by the GPU copy: release the CPU-side scene data
   scene.alphaAtlas.clear();
   scene.alphaAtlas.shrink_to_fit();

   state->resourcesReady.store(true, std::memory_order_release);
   PostChunkJob(renderDevice, state);
}

} // namespace

bool BakeGpuBake::IsSupported()
{
   const bgfx::Caps *caps = bgfx::getCaps();
   if ((caps->supported & BGFX_CAPS_COMPUTE) == 0)
      return false;
   if ((caps->formats[bgfx::TextureFormat::RGBA32F] & BGFX_CAPS_FORMAT_TEXTURE_IMAGE_WRITE) == 0)
      return false;
   if ((caps->formats[bgfx::TextureFormat::RGBA8] & BGFX_CAPS_FORMAT_TEXTURE_IMAGE_WRITE) == 0)
      return false;
   return true;
}

void BakeGpuBake::Start(RenderDevice *renderDevice, const std::shared_ptr<State> &state)
{
   state->readbackData.resize(static_cast<size_t>(state->width) * state->height * 4);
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
