// license:GPLv3+

#include "core/stdafx.h"
#include "bake/BakeRuntime.h"

#include "bake/BakeDirectLighting.h"
#include "bake/BakeGpuBake.h"
#include "bake/BakeGpuScene.h"

#include "ThreadPool.h"
#include "parts/pintable.h"
#include "renderer/IndexBuffer.h"
#include "renderer/MeshBuffer.h"
#include "renderer/RenderDevice.h"
#include "renderer/Sampler.h"
#include "renderer/Shader.h"
#include "renderer/VertexBuffer.h"

#if defined(ENABLE_BGFX)
#include <bgfx/bgfx.h>
#endif

namespace
{

using Clock = std::chrono::steady_clock;

// Atlas dimension budget. Bake texel density is meant to be stable in world units across tables,
// so the atlas must grow with the receiver surface instead of the density shrinking: at the fixed
// 0.25 texels/unit a dense table needs roughly 2500x2100 texels, and reducing density to fit a
// smaller budget makes the bake visibly blurrier than on simpler tables. The atlas-sized GPU
// textures scale with the atlas actually produced, so the budget only costs memory when content
// needs it; density reduction retries in BakeUV remain the last resort for truly extreme content.
// The budget itself is a user quality setting (memory/bake-time tradeoff), clamped to the texture
// dimension the active GPU backend supports.
uint32_t EffectiveAtlasMaxDimension(const PinTable *table)
{
   uint32_t dimension = table->GetSettings().GetPlayer_BakeAtlasMaxDimension() == 0 ? 4096u : 8192u;
#if defined(ENABLE_BGFX)
   const bgfx::Caps *caps = bgfx::getCaps();
   if (caps != nullptr && caps->limits.maxTextureSize != 0)
      dimension = min(dimension, static_cast<uint32_t>(caps->limits.maxTextureSize));
#endif
   return dimension;
}
constexpr uint32_t kHemisphereSamples = 64;
constexpr uint32_t kSamplesPerChunk = 8;
constexpr uint32_t kSampleChunks = kHemisphereSamples / kSamplesPerChunk;
constexpr uint32_t kFixedScale = 65535;
constexpr float kSurfaceBias = 0.5f;
constexpr float kMaxRayDistance = 2000.f;

double SecondsSince(const Clock::time_point &start) { return std::chrono::duration<double>(Clock::now() - start).count(); }

// Colorized diagnostic encoding of the light-index atlas: hue identifies the first occupied slot's
// light, brightness the number of occupied slots. The raw index bytes are too dark to inspect as an image.
void EncodeLightAssignmentPreview(const uint8_t *indices, const size_t pixelCount, uint8_t *dst)
{
   for (size_t pixel = 0; pixel < pixelCount; pixel++)
   {
      const uint8_t *const slots = indices + pixel * 4;
      int firstLight = 0;
      int occupied = 0;
      for (int slot = 0; slot < 4; slot++)
      {
         if (slots[slot] == 0)
            continue;
         if (firstLight == 0)
            firstLight = slots[slot];
         occupied++;
      }
      if (firstLight == 0)
      {
         dst[pixel * 4 + 0] = 0;
         dst[pixel * 4 + 1] = 0;
         dst[pixel * 4 + 2] = 0;
         dst[pixel * 4 + 3] = 255;
         continue;
      }
      const float hue = static_cast<float>(firstLight) * 0.61803398875f - floorf(static_cast<float>(firstLight) * 0.61803398875f);
      const float brightness = 0.35f + 0.65f * static_cast<float>(occupied) * 0.25f;
      const auto hueChannel = [hue](const float offset)
      {
         const float v = fmodf(hue * 6.f + offset, 6.f);
         return clamp(fabsf(v - 3.f) - 1.f, 0.f, 1.f);
      };
      const float r = hueChannel(0.f);
      const float g = hueChannel(4.f);
      const float b = hueChannel(2.f);
      dst[pixel * 4 + 0] = static_cast<uint8_t>(clamp(static_cast<int>(lroundf(r * brightness * 255.f)), 0, 255));
      dst[pixel * 4 + 1] = static_cast<uint8_t>(clamp(static_cast<int>(lroundf(g * brightness * 255.f)), 0, 255));
      dst[pixel * 4 + 2] = static_cast<uint8_t>(clamp(static_cast<int>(lroundf(b * brightness * 255.f)), 0, 255));
      dst[pixel * 4 + 3] = 255;
   }
}

} // namespace

struct BakeRuntime::PreparedData
{
   struct SpanCopy
   {
      uint32_t stableKey = 0;
      int ordinal = 0;
      vector<Vertex3D_Tex2> verts;
      vector<uint32_t> indices;
   };

   std::shared_ptr<const BakeScene> scene;
   std::unique_ptr<BakeBvh> bvh;
   BakeUvLayout uv;
   BakeReceiverSurface surface;
   vector<Vertex3D_NoTex2> gpuVertices;
   vector<uint32_t> gpuIndices;
   vector<uint8_t> uvRgb;
   // Content hashes of the extracted scene (see ComputeBakeKeys) and the previous generation this one
   // reuses the atlas of when positions changed but shapes did not (xatlas charting/packing skipped).
   uint64_t atlasKey = 0;
   uint64_t bakeKey = 0;
   // Atlas dimension budget this generation was prepared for (user quality setting, GPU-clamped);
   // folded into the atlas key so changing it invalidates the atlas like a shape change would.
   uint32_t atlasMaxDimension = 4096;
   std::shared_ptr<const PreparedData> reuseFrom;
   // Initial atlas textures allocated and filled on the prepare worker thread (they are large and their
   // initialization cost must not stall the game thread); PublishPreparedData only wraps them in samplers.
   std::shared_ptr<BaseTexture> initialAO;
   std::shared_ptr<BaseTexture> initialLightIndices;
   std::shared_ptr<BaseTexture> initialLightVisibility;
   std::shared_ptr<BaseTexture> uvTexture;
   vector<SpanCopy> spanCopies;
#if defined(ENABLE_BGFX)
   BakeGpuSceneData gpuScene;
#endif
   bool useGpu = false;
   uint64_t receiverTexelCount = 0;
   double extractionSeconds = 0.0;
   double prepareSeconds = 0.0;
   bool success = false;
   string error;
   std::atomic<float> prepareProgress { 0.f };
   std::atomic<bool> done { false };
};

struct BakeRuntime::BakeWork
{
   explicit BakeWork(std::shared_ptr<PreparedData> prepared)
      : prepared(std::move(prepared))
      , sums(static_cast<size_t>(this->prepared->uv.width) * this->prepared->uv.height)
      , bentSumsX(static_cast<size_t>(this->prepared->uv.width) * this->prepared->uv.height)
      , bentSumsY(static_cast<size_t>(this->prepared->uv.width) * this->prepared->uv.height)
      , bentSumsZ(static_cast<size_t>(this->prepared->uv.width) * this->prepared->uv.height)
      , counts(static_cast<size_t>(this->prepared->uv.width) * this->prepared->uv.height)
      , directLightIndices(static_cast<size_t>(this->prepared->uv.width) * this->prepared->uv.height * 4, 0)
      , directLightVisibility(static_cast<size_t>(this->prepared->uv.width) * this->prepared->uv.height * BakeDirectLighting::kSlotCount * BakeDirectLighting::kVisibilityBytesPerSlot, 255)
   {
      for (size_t i = 0; i < sums.size(); i++)
      {
         sums[i].store(0, std::memory_order_relaxed);
         bentSumsX[i].store(0.f, std::memory_order_relaxed);
         bentSumsY[i].store(0.f, std::memory_order_relaxed);
         bentSumsZ[i].store(0.f, std::memory_order_relaxed);
         counts[i].store(0, std::memory_order_relaxed);
      }
      const uint32_t height = this->prepared->uv.height;
      totalTasks = height * kSampleChunks;
      directTotalTasks = this->prepared->scene->lights.empty() ? 0 : height;
      if (directTotalTasks == 0)
         directDone.store(true, std::memory_order_relaxed);
   }

   std::shared_ptr<PreparedData> prepared;
   vector<std::atomic<uint32_t>> sums;
   vector<std::atomic<float>> bentSumsX;
   vector<std::atomic<float>> bentSumsY;
   vector<std::atomic<float>> bentSumsZ;
   vector<std::atomic<uint32_t>> counts;
   uint32_t totalTasks = 0;
   uint32_t directTotalTasks = 0;
   Clock::time_point start = Clock::now();

   std::atomic<uint32_t> tasksCompleted { 0 };
   std::atomic<uint32_t> directTasksCompleted { 0 };
   std::atomic<uint64_t> emittedRays { 0 };
   std::atomic<uint64_t> directLightRays { 0 };
   std::atomic<uint64_t> bakedLightTexels { 0 };
   std::atomic<uint64_t> truncatedLightTexels { 0 };
   std::atomic<uint64_t> receiverTexels { 0 };
   std::atomic<bool> finalDone { false };
   std::atomic<bool> directDone { false };

   vector<uint8_t> finalBakeData;
   vector<uint8_t> directLightIndices;
   vector<uint8_t> directLightVisibility;
   std::mutex finalErrorMutex;
   string finalError;
   double bakeSeconds = 0.0;
   float minAO = 1.f;
   float meanAO = 1.f;
   float maxAO = 1.f;

#if defined(ENABLE_BGFX)
   std::shared_ptr<BakeGpuBake::State> gpuState;
   std::atomic<bool> gpuFinishQueued { false };
   std::atomic<bool> gpuDirectFinishQueued { false };
   std::atomic<bool> gpuFallbackStarted { false };
#endif
};

namespace
{

void PrepareBakeData(std::shared_ptr<BakeRuntime::PreparedData> prepared, std::shared_ptr<std::atomic<bool>> cancel)
{
   const auto prepareStart = Clock::now();
   struct ResultAccess
   {
      // PreparedData is private to BakeRuntime; preparation is a friend-like local helper through public layout.
   };
   (void)sizeof(ResultAccess);

   if (cancel->load(std::memory_order_acquire))
   {
      prepared->done.store(true, std::memory_order_release);
      return;
   }

   BakeUvLayout uv;
   if (prepared->reuseFrom != nullptr)
   {
      // Atlas reuse: shapes are unchanged, so the previous generation's charting/packing is still a valid
      // parameterization. Only the pose-dependent data is refreshed: positions/normals of the xatlas output
      // vertices are re-fetched from the new scene through their source vertex links. The receiver surface,
      // UV diagnostic and span copies are pose-independent and copied verbatim.
      const BakeUvLayout &reuse = prepared->reuseFrom->uv;
      uv.success = true;
      uv.width = reuse.width;
      uv.height = reuse.height;
      uv.chartCount = reuse.chartCount;
      uv.requestedTexelsPerUnit = reuse.requestedTexelsPerUnit;
      uv.texelsPerUnit = reuse.texelsPerUnit;
      uv.utilization = reuse.utilization;
      uv.invalidVertexCount = reuse.invalidVertexCount;
      uv.indices = reuse.indices;
      uv.triMeshIndex = reuse.triMeshIndex;
      uv.triSourceTriangle = reuse.triSourceTriangle;
      uv.triScenePartIndex = reuse.triScenePartIndex;
      uv.meshes = reuse.meshes;
      uv.vertices.resize(reuse.vertices.size());
      const vector<Vertex3D_NoTex2> &sceneVertices = prepared->scene->vertices;
      for (size_t i = 0; i < reuse.vertices.size(); i++)
      {
         const BakeUvVertex &rv = reuse.vertices[i];
         BakeUvVertex &v = uv.vertices[i];
         v = rv;
         if (rv.sourceVertex < sceneVertices.size())
         {
            const Vertex3D_NoTex2 &sv = sceneVertices[rv.sourceVertex];
            v.x = sv.x;
            v.y = sv.y;
            v.z = sv.z;
            v.nx = sv.nx;
            v.ny = sv.ny;
            v.nz = sv.nz;
         }
      }
      // The receiver surface is not copied: its texels interpolate positions/normals, which are
      // pose-dependent, so it is re-rasterized below from the refreshed UV vertices (cheap compared
      // to the avoided xatlas charting).
      prepared->uvRgb = prepared->reuseFrom->uvRgb;
      prepared->spanCopies = prepared->reuseFrom->spanCopies;
      prepared->prepareProgress.store(0.76f, std::memory_order_relaxed);
   }
   else
   {
      BakeUvOptions uvOptions;
      uvOptions.texelsPerUnit = 0.25f;
      // Past one texel per VP unit the pitch is below the penumbra width of typical emitters and
      // below the on-screen pixel scale, so additional density has no visual effect: adaptive
      // filling of the atlas budget stops there.
      uvOptions.maxTexelsPerUnit = 1.f;
      uvOptions.padding = 2;
      uvOptions.maxDimension = prepared->atlasMaxDimension;
      // Density retries happen inside UV generation: chart computation is density-independent and
      // dominates the cost, so only the cheap packing step is repeated there.
      uv = BakeUV::Generate(*prepared->scene, uvOptions, cancel, &prepared->prepareProgress);
   }

   if (!uv.success)
   {
      prepared->error = uv.error.empty() ? "Bake UV generation failed"s : uv.error;
      prepared->prepareSeconds = SecondsSince(prepareStart);
      prepared->done.store(true, std::memory_order_release);
      return;
   }
   if (max(uv.width, uv.height) > prepared->atlasMaxDimension)
   {
      prepared->error = "Bake UV atlas exceeds the maximum dimension"s;
      prepared->prepareSeconds = SecondsSince(prepareStart);
      prepared->done.store(true, std::memory_order_release);
      return;
   }

   if (cancel->load(std::memory_order_acquire))
   {
      prepared->done.store(true, std::memory_order_release);
      return;
   }
   prepared->prepareProgress.store(0.76f, std::memory_order_relaxed);
   prepared->uv = std::move(uv);
   prepared->surface = BakeSurface::RasterizeReceivers(prepared->uv);
   if (!prepared->surface.success)
   {
      prepared->error = prepared->surface.error.empty() ? "Bake receiver rasterization failed"s : prepared->surface.error;
      prepared->prepareSeconds = SecondsSince(prepareStart);
      prepared->done.store(true, std::memory_order_release);
      return;
   }

   size_t receiverTexels = 0;
   for (const uint8_t covered : prepared->surface.coverage)
      receiverTexels += covered != 0 ? 1 : 0;
   if (receiverTexels == 0)
   {
      prepared->error = "Bake UV atlas contains no receiver texels"s;
      prepared->prepareSeconds = SecondsSince(prepareStart);
      prepared->done.store(true, std::memory_order_release);
      return;
   }

   if (cancel->load(std::memory_order_acquire))
   {
      prepared->done.store(true, std::memory_order_release);
      return;
   }
   prepared->prepareProgress.store(0.84f, std::memory_order_relaxed);
   if (prepared->reuseFrom == nullptr)
      prepared->uvRgb = BakeSurface::CreateUvDiagnosticRGB(prepared->uv, prepared->surface);
   prepared->gpuVertices.reserve(prepared->uv.vertices.size());
   const float invWidth = prepared->uv.width != 0 ? 1.f / static_cast<float>(prepared->uv.width) : 0.f;
   const float invHeight = prepared->uv.height != 0 ? 1.f / static_cast<float>(prepared->uv.height) : 0.f;
   for (const BakeUvVertex &v : prepared->uv.vertices)
      prepared->gpuVertices.push_back({ v.x, v.y, v.z, v.nx, v.ny, v.nz, v.u * invWidth, v.v * invHeight });
   prepared->gpuIndices = prepared->uv.indices;

   // Bake-aware render mesh copies: for each receiver span, compact the xatlas output vertices of
   // its triangles and rebuild them in render space (positions/normals/uv0 identical to the part's
   // own render mesh, captured untransformed at extraction time) with the bake UV as second UV set.
   const BakeScene &scene = *prepared->scene;
   if (prepared->reuseFrom == nullptr && scene.renderVertices.size() == scene.vertices.size())
   {
      std::unordered_map<uint32_t, vector<uint32_t>> spanTriangles;
      const size_t triangleCount = prepared->uv.indices.size() / 3;
      for (size_t tri = 0; tri < triangleCount; tri++)
         spanTriangles[prepared->uv.triScenePartIndex[tri]].push_back(static_cast<uint32_t>(tri));
      for (size_t spanIndex = 0; spanIndex < scene.parts.size(); spanIndex++)
      {
         const auto triIt = spanTriangles.find(static_cast<uint32_t>(spanIndex));
         const BakeScene::PartSpan &span = scene.parts[spanIndex];
         // Spans partially outside the playfield volume still own the excluded faces in the render
         // mesh: they must be drawn (unbaked: no occlusion, bent normal or baked direct shadows),
         // not dropped. A negative bake UV marks them, constant across the triangle since the volume
         // filter selects whole triangles, so the interpolation keeps the exact sentinel.
         if (triIt == spanTriangles.end() && span.unbakedIndices.empty())
            continue;
         BakeRuntime::PreparedData::SpanCopy copy;
         copy.stableKey = span.stableKey;
         copy.ordinal = span.submeshOrdinal;
         std::unordered_map<uint32_t, uint32_t> remap;
         if (triIt != spanTriangles.end())
            for (const uint32_t tri : triIt->second)
            {
               for (int c = 0; c < 3; c++)
               {
                  const uint32_t globalVertex = prepared->uv.indices[static_cast<size_t>(tri) * 3 + c];
                  const auto [remapIt, inserted] = remap.try_emplace(globalVertex, static_cast<uint32_t>(copy.verts.size()));
                  if (inserted)
                  {
                     const BakeUvVertex &bv = prepared->uv.vertices[globalVertex];
                     const Vertex3D_NoTex2 &rv = scene.renderVertices[bv.sourceVertex];
                     copy.verts.push_back({ rv.x, rv.y, rv.z, rv.nx, rv.ny, rv.nz, rv.tu, rv.tv, bv.u * invWidth, bv.v * invHeight });
                  }
                  copy.indices.push_back(remapIt->second);
               }
            }
         for (size_t i = 0; i + 2 < span.unbakedIndices.size(); i += 3)
            for (int c = 0; c < 3; c++)
            {
               const Vertex3D_NoTex2 &rv = scene.renderVertices[span.unbakedIndices[i + c]];
               copy.verts.push_back({ rv.x, rv.y, rv.z, rv.nx, rv.ny, rv.nz, rv.tu, rv.tv, -1.f, -1.f });
               copy.indices.push_back(static_cast<uint32_t>(copy.verts.size()) - 1);
            }
         prepared->spanCopies.push_back(std::move(copy));
      }
   }

   if (cancel->load(std::memory_order_acquire))
   {
      prepared->done.store(true, std::memory_order_release);
      return;
   }
   prepared->prepareProgress.store(0.90f, std::memory_order_relaxed);
   prepared->bvh = std::make_unique<BakeBvh>(prepared->scene->vertices, prepared->scene->indices);
   if (cancel->load(std::memory_order_acquire))
   {
      prepared->done.store(true, std::memory_order_release);
      return;
   }
   prepared->prepareProgress.store(0.96f, std::memory_order_relaxed);
#if defined(ENABLE_BGFX)
   if (prepared->useGpu)
      prepared->gpuScene = BakeGpuScene::Pack(*prepared->scene, prepared->surface, *prepared->bvh);
#endif
   // Atlas texture allocation/fill on the worker: the light visibility texture alone is 4x the atlas size
   if (cancel->load(std::memory_order_acquire))
   {
      prepared->done.store(true, std::memory_order_release);
      return;
   }
   {
      const uint32_t width = prepared->uv.width;
      const uint32_t height = prepared->uv.height;
      prepared->initialAO = BaseTexture::Create(width, height, BaseTexture::RGBA);
      prepared->initialLightIndices = BaseTexture::Create(width, height, BaseTexture::RGBA);
      prepared->initialLightVisibility = BaseTexture::Create(width * 2, height * 2, BaseTexture::RGBA);
      prepared->uvTexture = BaseTexture::Create(width, height, BaseTexture::RGBA);
      if (prepared->initialAO != nullptr)
      {
         uint8_t *const initialPixels = static_cast<uint8_t *>(prepared->initialAO->data());
         for (size_t pixel = 0, count = static_cast<size_t>(width) * height; pixel < count; pixel++)
         {
            initialPixels[pixel * 4 + 0] = 128;
            initialPixels[pixel * 4 + 1] = 128;
            initialPixels[pixel * 4 + 2] = 128;
            initialPixels[pixel * 4 + 3] = 255;
         }
         prepared->initialAO->SetName("BakeAO.Atlas"s);
         prepared->initialAO->SetIsOpaque(true);
      }
      if (prepared->initialLightIndices != nullptr)
      {
         memset(prepared->initialLightIndices->data(), 0, static_cast<size_t>(width) * height * 4);
         prepared->initialLightIndices->SetName("BakeAO.LightIndices"s);
         prepared->initialLightIndices->SetIsOpaque(true);
      }
      if (prepared->initialLightVisibility != nullptr)
      {
         memset(prepared->initialLightVisibility->data(), 255, static_cast<size_t>(width) * height * BakeDirectLighting::kSlotCount * BakeDirectLighting::kVisibilityBytesPerSlot);
         prepared->initialLightVisibility->SetName("BakeAO.LightVisibility"s);
         prepared->initialLightVisibility->SetIsOpaque(true);
      }
      if (prepared->uvTexture != nullptr)
      {
         const size_t uvPixelCount = min(static_cast<size_t>(width) * height, prepared->uvRgb.size() / 3);
         uint8_t *const uvPixels = static_cast<uint8_t *>(prepared->uvTexture->data());
         for (size_t pixel = 0; pixel < uvPixelCount; pixel++)
         {
            uvPixels[pixel * 4 + 0] = prepared->uvRgb[pixel * 3 + 0];
            uvPixels[pixel * 4 + 1] = prepared->uvRgb[pixel * 3 + 1];
            uvPixels[pixel * 4 + 2] = prepared->uvRgb[pixel * 3 + 2];
            uvPixels[pixel * 4 + 3] = 255;
         }
         prepared->uvTexture->SetName("BakeAO.UV"s);
         prepared->uvTexture->SetIsOpaque(true);
      }
   }
   prepared->receiverTexelCount = receiverTexels;
   prepared->prepareProgress.store(1.f, std::memory_order_relaxed);
   prepared->success = true;
   prepared->prepareSeconds = SecondsSince(prepareStart);
   prepared->done.store(true, std::memory_order_release);
}

void EncodeProgressBakeData(const std::shared_ptr<BakeRuntime::BakeWork> &work, const size_t pixel, uint8_t *dst)
{
   const BakeReceiverTexel &texel = work->prepared->surface.texels[pixel];
   const uint32_t count = work->counts[pixel].load(std::memory_order_relaxed);
   if (count == 0)
   {
      BakeSurface::EncodeBakeDataRGBA(dst, 1.f, texel.nx, texel.ny, texel.nz, texel.nx, texel.ny, texel.nz);
      return;
   }
   const double invCount = 1.0 / static_cast<double>(count);
   const float visibility = static_cast<float>(static_cast<double>(work->sums[pixel].load(std::memory_order_relaxed)) * (invCount / kFixedScale));
   const float bx = work->bentSumsX[pixel].load(std::memory_order_relaxed) * static_cast<float>(invCount);
   const float by = work->bentSumsY[pixel].load(std::memory_order_relaxed) * static_cast<float>(invCount);
   const float bz = work->bentSumsZ[pixel].load(std::memory_order_relaxed) * static_cast<float>(invCount);
   BakeSurface::EncodeBakeDataRGBA(dst, visibility, bx, by, bz, texel.nx, texel.ny, texel.nz);
}

void PostprocessBakeData(std::shared_ptr<BakeRuntime::BakeWork> work, const vector<uint8_t> &raw)
{
   const BakeReceiverSurface &surface = work->prepared->surface;
   const size_t pixelCount = static_cast<size_t>(surface.width) * surface.height;
   work->finalBakeData = BakeSurface::DenoiseBakeData(raw, surface, 2);
   BakeSurface::DilateRGBA(work->finalBakeData, surface.coverage, surface.width, surface.height, 2);

   double sum = 0.0;
   uint8_t minValue = 255;
   uint8_t maxValue = 0;
   uint64_t covered = 0;
   for (size_t pixel = 0; pixel < pixelCount; pixel++)
   {
      if (surface.coverage[pixel] == 0)
         continue;
      const uint8_t v = work->finalBakeData[pixel * 4 + 3];
      sum += static_cast<double>(v) * (1.0 / 255.0);
      minValue = min(minValue, v);
      maxValue = max(maxValue, v);
      covered++;
   }
   work->meanAO = covered != 0 ? static_cast<float>(sum / static_cast<double>(covered)) : 1.f;
   work->minAO = covered != 0 ? static_cast<float>(minValue) * (1.f / 255.f) : 1.f;
   work->maxAO = covered != 0 ? static_cast<float>(maxValue) * (1.f / 255.f) : 1.f;
   work->bakeSeconds = SecondsSince(work->start);
   work->finalDone.store(true, std::memory_order_release);
}

void FinishBake(std::shared_ptr<BakeRuntime::BakeWork> work)
{
   const BakeReceiverSurface &surface = work->prepared->surface;
   const size_t pixelCount = surface.coverage.size();
   vector<uint8_t> raw(pixelCount * 4);
   for (size_t pixel = 0; pixel < pixelCount; pixel++)
   {
      raw[pixel * 4 + 0] = 128;
      raw[pixel * 4 + 1] = 128;
      raw[pixel * 4 + 2] = 128;
      raw[pixel * 4 + 3] = 255;
      if (surface.coverage[pixel] != 0)
         EncodeProgressBakeData(work, pixel, &raw[pixel * 4]);
   }
   PostprocessBakeData(work, raw);
}

#if defined(ENABLE_BGFX)
void FinishGpuBake(std::shared_ptr<BakeRuntime::BakeWork> work)
{
   // The finalize compute pass already encoded the RGBA8 layout on the GPU; the readback is
   // the raw bake data, post-processed exactly like the CPU engine's output.
   vector<uint8_t> raw = work->gpuState->readbackData;
   if (work->gpuState->readbackBottomUp)
   {
      // GL backends return texture rows bottom-up: flip back to the top-down atlas layout
      const uint32_t width = work->prepared->uv.width;
      const uint32_t height = work->prepared->uv.height;
      vector<uint8_t> flipped(raw.size());
      for (uint32_t y = 0; y < height; y++)
         memcpy(&flipped[static_cast<size_t>(y) * width * 4], &raw[static_cast<size_t>(height - 1 - y) * width * 4], static_cast<size_t>(width) * 4);
      raw = std::move(flipped);
   }
   PostprocessBakeData(work, raw);
   work->receiverTexels.store(work->prepared->receiverTexelCount, std::memory_order_relaxed);
   work->emittedRays.store(work->prepared->receiverTexelCount * 64, std::memory_order_relaxed); // nominal sample count per texel
   vector<uint8_t>().swap(work->gpuState->readbackData);
}

void FinishGpuDirectBake(std::shared_ptr<BakeRuntime::BakeWork> work)
{
   // Decode the three GPU output atlases back into the CPU engine's packed direct-light layout,
   // then use the exact same geometry-aware denoising and dilation post-process.
   const BakeGpuBake::State &gpu = *work->gpuState;
   const BakeReceiverSurface &surface = work->prepared->surface;
   const uint32_t width = surface.width;
   const uint32_t height = surface.height;
   const size_t rowBytes = static_cast<size_t>(width) * 4;
   for (uint32_t y = 0; y < height; y++)
   {
      const uint32_t srcY = gpu.readbackBottomUp ? height - 1 - y : y;
      memcpy(&work->directLightIndices[static_cast<size_t>(y) * rowBytes], &gpu.directIndicesReadbackData[static_cast<size_t>(srcY) * rowBytes], rowBytes);
   }

   const uint32_t packedWidth = width * 2;
   const uint32_t packedHeight = height * 2;
   for (uint32_t y = 0; y < height; y++)
      for (uint32_t x = 0; x < width; x++)
         for (uint32_t slot = 0; slot < BakeDirectLighting::kSlotCount; slot++)
         {
            const uint32_t tx = x * 2 + (slot & 1u);
            const uint32_t ty = y * 2 + (slot >> 1);
            const uint32_t srcY = gpu.readbackBottomUp ? packedHeight - 1 - ty : ty;
            const size_t srcPixel = (static_cast<size_t>(srcY) * packedWidth + tx) * BakeDirectLighting::kVisibilityBytesPerSlot;
            for (uint32_t channel = 0; channel < BakeDirectLighting::kChannelCount; channel++)
               work->directLightVisibility[BakeDirectLighting::PackedVisibilityOffset(x, y, width, slot, channel)] = gpu.directVisibilityReadbackData[srcPixel + channel];
         }

   uint64_t rays = 0;
   uint64_t bakedTexels = 0;
   uint64_t truncatedTexels = 0;
   for (uint32_t y = 0; y < height; y++)
      for (uint32_t x = 0; x < width; x++)
      {
         const size_t pixel = static_cast<size_t>(y) * width + x;
         if (surface.coverage[pixel] == 0)
            continue;
         const uint32_t srcY = gpu.readbackBottomUp ? height - 1 - y : y;
         const size_t statsPixel = (static_cast<size_t>(srcY) * width + x) * 4;
         const uint32_t evaluated = gpu.directStatsReadbackData[statsPixel + 1];
         const uint32_t influencing = gpu.directStatsReadbackData[statsPixel + 2];
         rays += gpu.directStatsReadbackData[statsPixel + 0];
         if (work->directLightIndices[pixel * 4] != 0)
            bakedTexels++;
         if (influencing > evaluated)
            truncatedTexels++;
      }
   work->directLightRays.store(rays, std::memory_order_relaxed);
   work->bakedLightTexels.store(bakedTexels, std::memory_order_relaxed);
   work->truncatedLightTexels.store(truncatedTexels, std::memory_order_relaxed);

   BakeDirectLighting::PostprocessLightData(work->directLightIndices, work->directLightVisibility, surface);
   vector<uint8_t>().swap(work->gpuState->directIndicesReadbackData);
   vector<uint8_t>().swap(work->gpuState->directVisibilityReadbackData);
   vector<uint8_t>().swap(work->gpuState->directStatsReadbackData);
   work->directDone.store(true, std::memory_order_release);
}
#endif

void FailBake(std::shared_ptr<BakeRuntime::BakeWork> work, const std::shared_ptr<std::atomic<bool>> &cancel, const string &error)
{
   {
      const std::lock_guard lock(work->finalErrorMutex);
      if (work->finalError.empty())
         work->finalError = error;
   }
   if (cancel)
      cancel->store(true, std::memory_order_release);
   work->directDone.store(true, std::memory_order_release);
   work->finalDone.store(true, std::memory_order_release);
}

void BakeRows(std::shared_ptr<BakeRuntime::BakeWork> work, std::shared_ptr<std::atomic<bool>> cancel, const uint32_t chunk, const uint32_t y)
{
   if (cancel->load(std::memory_order_acquire))
      return;

   const BakeReceiverSurface &surface = work->prepared->surface;
   const BakeScene &scene = *work->prepared->scene;
   const BakeBvh &bvh = *work->prepared->bvh;
   const uint32_t firstSample = chunk * kSamplesPerChunk;
   for (uint32_t x = 0; x < surface.width; x++)
   {
      const size_t pixel = static_cast<size_t>(y) * surface.width + x;
      if (surface.coverage[pixel] == 0)
         continue;
      const BakeReceiverTexel &texel = surface.texels[pixel];
      uint32_t rays = 0;
      const BakeAOSample sample = BakeEnvironmentAO::SampleAOAndBentNormalChunk(
         scene, bvh, texel.x, texel.y, texel.z, texel.nx, texel.ny, texel.nz, kHemisphereSamples, firstSample, kSamplesPerChunk, pixel + 1, kSurfaceBias, kMaxRayDistance, &rays);
      if (cancel->load(std::memory_order_acquire))
         return;
      work->sums[pixel].fetch_add(static_cast<uint32_t>(lroundf(clamp(sample.visibility, 0.f, 1.f) * static_cast<float>(rays) * kFixedScale)), std::memory_order_relaxed);
      work->bentSumsX[pixel].fetch_add(sample.bentX * static_cast<float>(rays), std::memory_order_relaxed);
      work->bentSumsY[pixel].fetch_add(sample.bentY * static_cast<float>(rays), std::memory_order_relaxed);
      work->bentSumsZ[pixel].fetch_add(sample.bentZ * static_cast<float>(rays), std::memory_order_relaxed);
      work->counts[pixel].fetch_add(rays, std::memory_order_relaxed);
      work->emittedRays.fetch_add(rays, std::memory_order_relaxed);
      if (chunk == 0)
         work->receiverTexels.fetch_add(1, std::memory_order_relaxed);
   }

   const uint32_t completed = work->tasksCompleted.fetch_add(1, std::memory_order_acq_rel) + 1;
   if (completed == work->totalTasks && !cancel->load(std::memory_order_acquire))
   {
      try
      {
         FinishBake(work);
      }
      catch (const std::exception &e)
      {
         FailBake(work, cancel, e.what());
      }
      catch (...)
      {
         FailBake(work, cancel, "Bake finalization failed"s);
      }
   }
}

void FinishDirectBake(std::shared_ptr<BakeRuntime::BakeWork> work)
{
   BakeDirectLighting::PostprocessLightData(work->directLightIndices, work->directLightVisibility, work->prepared->surface);
   work->directDone.store(true, std::memory_order_release);
}

void BakeDirectRows(std::shared_ptr<BakeRuntime::BakeWork> work, std::shared_ptr<std::atomic<bool>> cancel, const uint32_t y)
{
   if (cancel->load(std::memory_order_acquire))
      return;

   const BakeReceiverSurface &surface = work->prepared->surface;
   const BakeScene &scene = *work->prepared->scene;
   const BakeBvh &bvh = *work->prepared->bvh;
   for (uint32_t x = 0; x < surface.width; x++)
   {
      const size_t pixel = static_cast<size_t>(y) * surface.width + x;
      if (surface.coverage[pixel] == 0)
         continue;
      const BakeDirectLighting::TexelResult result = BakeDirectLighting::BakeTexel(scene, bvh, surface.texels[pixel], pixel + 1, kSurfaceBias);
      memcpy(&work->directLightIndices[pixel * 4], result.lightIds, 4);
      for (uint32_t slot = 0; slot < BakeDirectLighting::kSlotCount; slot++)
         for (uint32_t channel = 0; channel < BakeDirectLighting::kChannelCount; channel++)
            work->directLightVisibility[BakeDirectLighting::PackedVisibilityOffset(x, y, surface.width, slot, channel)]
               = result.visibility[slot * BakeDirectLighting::kChannelCount + channel];
      work->directLightRays.fetch_add(result.rays, std::memory_order_relaxed);
      if (result.lightIds[0] != 0)
         work->bakedLightTexels.fetch_add(1, std::memory_order_relaxed);
      if (result.unevaluatedLightCount != 0)
         work->truncatedLightTexels.fetch_add(1, std::memory_order_relaxed);
      if (cancel->load(std::memory_order_acquire))
         return;
   }

   const uint32_t completed = work->directTasksCompleted.fetch_add(1, std::memory_order_acq_rel) + 1;
   if (completed == work->directTotalTasks && !cancel->load(std::memory_order_acquire))
      FinishDirectBake(work);
}

void EnqueueCpuDirectBakeTasks(progschj::ThreadPool *pool, std::shared_ptr<BakeRuntime::BakeWork> work, std::shared_ptr<std::atomic<bool>> cancel, const uint32_t height)
{
   if (work->directTotalTasks == 0)
      return;
   for (uint32_t y = 0; y < height; y++)
      pool->enqueue(
         [work, cancel, y]() mutable
         {
            try
            {
               BakeDirectRows(work, cancel, y);
            }
            catch (const std::exception &e)
            {
               FailBake(work, cancel, e.what());
            }
            catch (...)
            {
               FailBake(work, cancel, "Direct light bake worker failed"s);
            }
         });
}

void EnqueueCpuBakeTasks(progschj::ThreadPool *pool, std::shared_ptr<BakeRuntime::BakeWork> work, std::shared_ptr<std::atomic<bool>> cancel, const uint32_t height)
{
   for (uint32_t chunk = 0; chunk < kSampleChunks; chunk++)
      for (uint32_t y = 0; y < height; y++)
         pool->enqueue(
            [work, cancel, chunk, y]() mutable
            {
               try
               {
                  BakeRows(work, cancel, chunk, y);
               }
               catch (const std::exception &e)
               {
                  FailBake(work, cancel, e.what());
               }
               catch (...)
               {
                  FailBake(work, cancel, "Bake worker failed"s);
               }
            });
}

} // namespace

BakeRuntime::BakeRuntime(RenderDevice *renderDevice)
   : m_renderDevice(renderDevice)
{
   const unsigned int hardware = std::thread::hardware_concurrency();
   const size_t workerCount = clamp(static_cast<int>(hardware / 2), 1, 3);
   m_pool = std::make_unique<progschj::ThreadPool>(workerCount);
}

BakeRuntime::~BakeRuntime()
{
   Reset();
   m_pool->wait_until_nothing_in_flight();
   m_pool.reset();
}

void BakeRuntime::CancelInFlight()
{
   if (m_cancel)
      m_cancel->store(true, std::memory_order_release);
}

void BakeRuntime::Invalidate(const bool force)
{
   // Lazy revalidation: the in-flight generation keeps progressing while the edit debounces, then the
   // re-extracted scene hashes decide what actually changed (see BeginPrepare): unchanged inputs keep
   // everything as-is (the in-flight generation included, when it already targets the same inputs),
   // rigid moves reuse the atlas, and only shape changes fully reprepare. Cancellation is deferred to
   // that classification so spurious or net-zero edits never lose bake progress.
   m_dirty = true;
   m_dirtyForce = force;
   m_dirtyStart = Clock::now();
}

void BakeRuntime::Reset()
{
   CancelInFlight();
   m_cancel = nullptr;
   m_dirty = false;
   m_prepared = nullptr;
   m_work = nullptr;
   m_meshBuffer = nullptr;
   m_aoSampler = nullptr;
   m_uvSampler = nullptr;
   m_lightIndexSampler = nullptr;
   m_lightVisibilitySampler = nullptr;
   m_lightAssignmentSampler = nullptr;
   m_lightLookup.clear();
   m_pendingRenderMeshes.clear();
   m_renderMeshes.clear();
   m_renderMeshLookup.clear();
   m_renderMeshByBuffer.clear();
   m_finalPublished = false;
   m_publishedBakeKey = 0;
   m_publishedAtlasKey = 0;
   m_meshCopiesAtlasKey = 0;
   m_lastSuccessfulPrepare = nullptr;
   m_state = State::Idle;
   m_stateStart = Clock::now();
   m_lastPreview = Clock::time_point::min();
   const std::lock_guard lock(m_statusMutex);
   m_status = Status();
}

void BakeRuntime::BeginPrepare(PinTable *table)
{
   if (!m_dirty && m_state != State::Idle && m_state != State::Debounce)
      return;
   m_dirty = false;
   const auto extractionStart = Clock::now();
   if (m_extractionBegin)
      m_extractionBegin();
   std::unique_ptr<BakeScene> extracted = BakeScene::Extract(table);
   if (m_extractionEnd)
      m_extractionEnd();
   const double extractionSeconds = SecondsSince(extractionStart);
   if (extracted == nullptr || extracted->stats.receiverTriangleCount == 0)
   {
      m_state = State::Error;
      const std::lock_guard lock(m_statusMutex);
      m_status.state = m_state;
      m_status.error = "No static receiver geometry is available for baking"s;
      m_status.extractionSeconds = extractionSeconds;
      return;
   }

   // Classify the invalidation by content-hashing the re-extracted scene. When the in-flight generation
   // already targets exactly these inputs, the edit is a no-op for the bake (shading-only edit, reverted
   // edit, bake-irrelevant editor operation): let it finish instead of losing its progress. Same when the
   // published bake is already up to date: keep it exactly as it is.
   const uint32_t atlasMaxDimension = EffectiveAtlasMaxDimension(table);
   uint64_t atlasKey = 0;
   uint64_t bakeKey = 0;
   ComputeBakeKeys(*extracted, atlasKey, bakeKey);
   atlasKey ^= 0x9E3779B97F4A7C15ull * static_cast<uint64_t>(atlasMaxDimension);
   if (!m_dirtyForce && (m_state == State::Preparing || m_state == State::Baking) && m_prepared != nullptr && m_prepared->bakeKey == bakeKey)
   {
      PLOGI << "Bake revalidation: inputs unchanged, the in-flight bake already targets them and continues";
      return;
   }
   if (!m_dirtyForce && m_state == State::Complete && bakeKey == m_publishedBakeKey)
   {
      PLOGI << "Bake revalidation: bake inputs unchanged, keeping the published bake";
      return;
   }
   m_dirtyForce = false;

   // The edit really affects the bake: the in-flight generation (if any) is now known to be useless
   CancelInFlight();
   m_cancel = nullptr;

   // The atlas depends only on render-space shapes, not poses: rigid moves/rotations keep it valid and the
   // costly xatlas charting/packing, receiver rasterization and mesh copies are reused, leaving only the
   // raytracing to redo. Only reuse completed preparations: in-flight ones may still be written to.
   std::shared_ptr<const PreparedData> reuseFrom;
   if (m_lastSuccessfulPrepare != nullptr && m_lastSuccessfulPrepare->atlasKey == atlasKey)
      reuseFrom = m_lastSuccessfulPrepare;
   if (reuseFrom == nullptr)
   {
      // Full reprepare: the baked output, overlay mesh and bake-aware mesh copies are all stale, release them
      m_meshBuffer = nullptr;
      m_aoSampler = nullptr;
      m_uvSampler = nullptr;
      m_lightIndexSampler = nullptr;
      m_lightVisibilitySampler = nullptr;
      m_lightAssignmentSampler = nullptr;
      m_pendingRenderMeshes.clear();
      m_renderMeshes.clear();
      m_renderMeshLookup.clear();
      m_renderMeshByBuffer.clear();
      m_meshCopiesAtlasKey = 0;
   }
   m_lightLookup.clear();

   std::shared_ptr<PreparedData> prepared = std::make_shared<PreparedData>();
   prepared->scene = std::shared_ptr<const BakeScene>(std::move(extracted));
   prepared->extractionSeconds = extractionSeconds;
   prepared->atlasKey = atlasKey;
   prepared->bakeKey = bakeKey;
   prepared->atlasMaxDimension = atlasMaxDimension;
   prepared->reuseFrom = reuseFrom;
   if (reuseFrom != nullptr)
      PLOGI << "Bake revalidation: shapes unchanged, reusing the atlas and rebaking the lighting only";
#if defined(ENABLE_BGFX)
   // 0 = automatic (GPU when supported), 1 = CPU reference engine, 2 = forced GPU
   const int engineSetting = table->GetSettings().GetPlayer_BakeAOEngine();
   const bool gpuSupported = BakeGpuBake::IsSupported();
   prepared->useGpu = engineSetting == 2 ? gpuSupported : engineSetting == 0 && gpuSupported;
   if (engineSetting == 2 && !gpuSupported)
      PLOGW << "GPU bake was requested but the active backend does not support compute/image-write: falling back to the CPU engine";
#endif
   m_prepared = prepared;
   m_cancel = std::make_shared<std::atomic<bool>>(false);
   std::shared_ptr<std::atomic<bool>> cancel = m_cancel;
   m_state = State::Preparing;
   m_stateStart = Clock::now();
   {
      const std::lock_guard lock(m_statusMutex);
      m_status = Status();
      m_status.state = m_state;
      m_status.extractionSeconds = extractionSeconds;
   }
   PLOGI << "Bake extraction: " << prepared->scene->stats.vertexCount << " vertices, " << prepared->scene->stats.triangleCount << " triangles ("
         << prepared->scene->stats.receiverTriangleCount << " receiver, " << prepared->scene->stats.occluderTriangleCount << " occluder) in " << extractionSeconds * 1000.0 << " ms";
   m_pool->enqueue(
      [prepared, cancel]() mutable
      {
         try
         {
            PrepareBakeData(prepared, cancel);
         }
         catch (const std::exception &e)
         {
            prepared->error = e.what();
            prepared->done.store(true, std::memory_order_release);
         }
         catch (...)
         {
            prepared->error = "Bake preparation failed"s;
            prepared->done.store(true, std::memory_order_release);
         }
      });
}

void BakeRuntime::PublishPreparedData()
{
   if (!m_prepared->success)
   {
      m_state = State::Error;
      const std::lock_guard lock(m_statusMutex);
      m_status.state = m_state;
      m_status.error = m_prepared->error;
      m_status.extractionSeconds = m_prepared->extractionSeconds;
      m_status.prepareSeconds = m_prepared->prepareSeconds;
      if (!m_prepared->error.empty())
         PLOGW << "Bake preparation failed after " << m_prepared->prepareSeconds << " s: " << m_prepared->error;
      return;
   }
   m_lastSuccessfulPrepare = m_prepared;

   const uint32_t width = m_prepared->uv.width;
   const uint32_t height = m_prepared->uv.height;
   std::shared_ptr<VertexBuffer> vertexBuffer
      = std::make_shared<VertexBuffer>(m_renderDevice, static_cast<unsigned int>(m_prepared->gpuVertices.size()), reinterpret_cast<const float *>(m_prepared->gpuVertices.data()));
   std::shared_ptr<IndexBuffer> indexBuffer = std::make_shared<IndexBuffer>(m_renderDevice, m_prepared->gpuIndices);
   m_meshBuffer = std::make_shared<MeshBuffer>("BakeAO.Receivers"s, vertexBuffer, indexBuffer, true);

   // Atlas-sized bake textures. On an atlas-reusing regeneration the samplers of the previous generation
   // are still alive with matching dimensions: keep them (their content is overwritten as the bake
   // progresses) instead of paying the large allocation/fill cost on the game thread again.
   const bool reuseSamplers = m_prepared->reuseFrom != nullptr && m_aoSampler != nullptr && m_lightIndexSampler != nullptr && m_lightVisibilitySampler != nullptr
      && static_cast<uint32_t>(m_aoSampler->GetWidth()) == width && static_cast<uint32_t>(m_aoSampler->GetHeight()) == height;
   if (!reuseSamplers)
   {
      if (m_prepared->initialAO == nullptr || m_prepared->initialLightIndices == nullptr || m_prepared->initialLightVisibility == nullptr)
      {
         m_state = State::Error;
         const std::lock_guard lock(m_statusMutex);
         m_status.state = m_state;
         m_status.error = "Failed to allocate the bake atlas textures"s;
         return;
      }
      m_aoSampler = std::make_shared<Sampler>(m_renderDevice, "BakeAO.Atlas"s, m_prepared->initialAO, true);
      m_lightIndexSampler = std::make_shared<Sampler>(m_renderDevice, "BakeAO.LightIndices"s, m_prepared->initialLightIndices, true);
      m_lightVisibilitySampler = std::make_shared<Sampler>(m_renderDevice, "BakeAO.LightVisibility"s, m_prepared->initialLightVisibility, true);
   }

   if ((m_uvSampler == nullptr || m_prepared->reuseFrom == nullptr) && m_prepared->uvTexture != nullptr)
      m_uvSampler = std::make_shared<Sampler>(m_renderDevice, "BakeAO.UV"s, m_prepared->uvTexture, true);

   // Bake-aware render mesh copies only depend on render-space geometry and the atlas UVs, so an
   // atlas-reusing regeneration keeps the existing ones instead of re-uploading every part mesh.
   const bool reuseMeshCopies = m_prepared->reuseFrom != nullptr && m_meshCopiesAtlasKey == m_prepared->atlasKey && (!m_pendingRenderMeshes.empty() || !m_renderMeshes.empty());
   if (!reuseMeshCopies)
   {
      m_pendingRenderMeshes.clear();
      m_renderMeshes.clear();
      m_renderMeshLookup.clear();
      m_renderMeshByBuffer.clear();
      const BakeScene &scene = *m_prepared->scene;
      for (const PreparedData::SpanCopy &copy : m_prepared->spanCopies)
      {
         if (copy.stableKey >= scene.partOwners.size() || scene.partOwners[copy.stableKey] == nullptr)
            continue;
         std::shared_ptr<VertexBuffer> copyVB = std::make_shared<VertexBuffer>(
            m_renderDevice, static_cast<unsigned int>(copy.verts.size()), reinterpret_cast<const float *>(copy.verts.data()), false, VertexFormat::VF_POS_NORMAL_TEX2);
         std::shared_ptr<IndexBuffer> copyIB = std::make_shared<IndexBuffer>(m_renderDevice, copy.indices);
         BakeRenderMeshEntry entry;
         entry.owner = scene.partOwners[copy.stableKey];
         entry.submeshOrdinal = copy.ordinal;
         entry.mesh = std::make_shared<MeshBuffer>("BakeAO.PartCopy"s, copyVB, copyIB, true);
         entry.invSpaceTransform = copy.stableKey < scene.partInvSpaceTransforms.size() ? scene.partInvSpaceTransforms[copy.stableKey] : Matrix3D::MatrixIdentity();
         m_pendingRenderMeshes.push_back(std::move(entry));
      }
      m_meshCopiesAtlasKey = m_prepared->atlasKey;
   }
   else
   {
      // Reused mesh copies: their geometry and bake UVs are pose-independent, but the playfield-to-shading
      // frame conversion of baked bent normals is not (it follows the part's rotation), so refresh it from
      // the new extraction. Entries are matched to the new scene through their owner pointer.
      const BakeScene &scene = *m_prepared->scene;
      const auto refreshEntry = [&scene](BakeRenderMeshEntry &entry)
      {
         for (size_t key = 1; key < scene.partOwners.size(); key++)
            if (scene.partOwners[key] == entry.owner)
            {
               entry.invSpaceTransform = key < scene.partInvSpaceTransforms.size() ? scene.partInvSpaceTransforms[key] : Matrix3D::MatrixIdentity();
               break;
            }
      };
      for (BakeRenderMeshEntry &entry : m_pendingRenderMeshes)
         refreshEntry(entry);
      for (BakeRenderMeshEntry &entry : m_renderMeshes)
         refreshEntry(entry);
   }

   PLOGI << "Bake preparation: " << width << 'x' << height << " atlas, utilization " << m_prepared->uv.utilization << ", density " << m_prepared->uv.texelsPerUnit << " texels/unit, "
         << m_prepared->uv.vertices.size() << " GPU vertices in " << m_prepared->prepareSeconds * 1000.0 << " ms";
   StartBake();
}

void BakeRuntime::StartBake()
{
   m_work = std::make_shared<BakeWork>(m_prepared);
   m_bakeStart = Clock::now();
   m_lastPreview = Clock::time_point::min();
   m_finalPublished = false;
   m_state = State::Baking;
   m_stateStart = Clock::now();
   {
      const std::lock_guard lock(m_statusMutex);
      m_status.state = m_state;
      m_status.width = m_prepared->uv.width;
      m_status.height = m_prepared->uv.height;
      m_status.utilization = m_prepared->uv.utilization;
      m_status.invalidVertexCount = m_prepared->uv.invalidVertexCount;
      m_status.extractionSeconds = m_prepared->extractionSeconds;
      m_status.prepareSeconds = m_prepared->prepareSeconds;
      m_status.progress = 0.f;
      m_status.atlasReused = m_prepared->reuseFrom != nullptr;
      m_status.bakedLightCount = static_cast<uint32_t>(m_prepared->scene->lights.size());
      auto bakedLightNames = std::make_shared<vector<string>>();
      for (const BakeScene::LightEntry &light : m_prepared->scene->lights)
         bakedLightNames->push_back(light.name);
      m_status.bakedLightNames = std::move(bakedLightNames);
   }

   std::shared_ptr<BakeWork> work = m_work;
   std::shared_ptr<std::atomic<bool>> cancel = m_cancel;
   const uint32_t height = m_prepared->uv.height;
#if defined(ENABLE_BGFX)
   if (m_prepared->useGpu && m_prepared->gpuScene.success)
   {
      work->gpuState = std::make_shared<BakeGpuBake::State>();
      work->gpuState->scene = std::move(m_prepared->gpuScene);
      work->gpuState->width = m_prepared->uv.width;
      work->gpuState->height = height;
      work->gpuState->totalSamples = kHemisphereSamples;
      work->gpuState->samplesPerChunk = kSamplesPerChunk;
      work->gpuState->surfaceBias = kSurfaceBias;
      work->gpuState->maxDistance = kMaxRayDistance;
      work->gpuState->directLightCount = static_cast<uint32_t>(m_prepared->scene->lights.size());
      work->gpuState->cancel = cancel;
      BakeGpuBake::Start(m_renderDevice, work->gpuState);
      PLOGI << "Bake environment data: using the GPU compute engine";
      return;
   }
#endif
   EnqueueCpuBakeTasks(m_pool.get(), work, cancel, height);
   EnqueueCpuDirectBakeTasks(m_pool.get(), work, cancel, height);
}

void BakeRuntime::UpdatePreview(const bool force)
{
   if (m_aoSampler == nullptr || m_work == nullptr || m_prepared == nullptr)
      return;
#if defined(ENABLE_BGFX)
   if (m_work->gpuState != nullptr)
      return; // GPU bakes complete in seconds: no mid-bake preview (counts stay empty on this path)
#endif
   const Clock::time_point now = Clock::now();
   if (!force && m_lastPreview != Clock::time_point::min() && std::chrono::duration<double>(now - m_lastPreview).count() < 0.25)
      return;
   m_lastPreview = now;

   const uint32_t width = m_prepared->uv.width;
   const uint32_t height = m_prepared->uv.height;
   const size_t pixelCount = static_cast<size_t>(width) * height;
   std::shared_ptr<BaseTexture> snapshot = BaseTexture::Create(width, height, BaseTexture::RGBA);
   if (snapshot == nullptr)
      return;
   uint8_t *const pixels = static_cast<uint8_t *>(snapshot->data());
   for (size_t pixel = 0; pixel < pixelCount; pixel++)
      EncodeProgressBakeData(m_work, pixel, &pixels[pixel * 4]);
   m_aoSampler->UpdateTexture(snapshot, true);
}

void BakeRuntime::PublishCompletedBake()
{
   if (m_finalPublished || m_work == nullptr)
      return;
   m_finalPublished = true;

   if (!m_work->finalError.empty())
   {
      m_state = State::Error;
      const std::lock_guard lock(m_statusMutex);
      m_status.state = m_state;
      m_status.error = m_work->finalError;
      return;
   }

   const uint32_t width = m_prepared->uv.width;
   const uint32_t height = m_prepared->uv.height;
   std::shared_ptr<BaseTexture> finalTexture = BaseTexture::Create(width, height, BaseTexture::RGBA);
   std::shared_ptr<BaseTexture> finalLightIndices = BaseTexture::Create(width, height, BaseTexture::RGBA);
   std::shared_ptr<BaseTexture> finalLightVisibility = BaseTexture::Create(width * 2, height * 2, BaseTexture::RGBA);
   if (finalTexture == nullptr || finalLightIndices == nullptr || finalLightVisibility == nullptr)
   {
      m_state = State::Error;
      const std::lock_guard lock(m_statusMutex);
      m_status.state = m_state;
      m_status.error = "Failed to allocate the final bake atlas textures"s;
      return;
   }
   memcpy(finalTexture->data(), m_work->finalBakeData.data(), min(static_cast<size_t>(width) * height * 4, m_work->finalBakeData.size()));
   m_aoSampler->UpdateTexture(finalTexture, true);
   memcpy(finalLightIndices->data(), m_work->directLightIndices.data(), min(static_cast<size_t>(width) * height * 4, m_work->directLightIndices.size()));
   m_lightIndexSampler->UpdateTexture(finalLightIndices, true);
   memcpy(finalLightVisibility->data(), m_work->directLightVisibility.data(),
      min(static_cast<size_t>(width) * height * BakeDirectLighting::kSlotCount * BakeDirectLighting::kVisibilityBytesPerSlot, m_work->directLightVisibility.size()));
   m_lightVisibilitySampler->UpdateTexture(finalLightVisibility, true);

   m_lightLookup.clear();
   for (size_t i = 0; i < m_prepared->scene->lights.size(); i++)
      if (m_prepared->scene->lights[i].owner != nullptr)
         m_lightLookup[m_prepared->scene->lights[i].owner] = static_cast<int>(i);

   // On an atlas-reusing regeneration there are no new mesh copies: the active ones are kept as-is.
   if (!m_pendingRenderMeshes.empty())
   {
      m_renderMeshes = std::move(m_pendingRenderMeshes);
      m_pendingRenderMeshes.clear();
   }
   m_renderMeshLookup.clear();
   m_renderMeshByBuffer.clear();
   for (size_t i = 0; i < m_renderMeshes.size(); i++)
   {
      const BakeRenderMeshEntry &entry = m_renderMeshes[i];
      m_renderMeshLookup[std::make_pair(entry.owner, entry.submeshOrdinal)] = i;
      m_renderMeshByBuffer[entry.mesh.get()] = i;
   }
   m_publishedBakeKey = m_prepared->bakeKey;
   m_publishedAtlasKey = m_prepared->atlasKey;

   m_work->bakeSeconds = SecondsSince(m_work->start);
   m_state = State::Complete;
   m_stateStart = Clock::now();
   {
      const std::lock_guard lock(m_statusMutex);
      m_status.state = m_state;
      m_status.progress = 1.f;
      m_status.width = width;
      m_status.height = height;
      m_status.utilization = m_prepared->uv.utilization;
      m_status.receiverTexels = m_work->receiverTexels.load(std::memory_order_relaxed);
      m_status.emittedRays = m_work->emittedRays.load(std::memory_order_relaxed);
      m_status.directLightRays = m_work->directLightRays.load(std::memory_order_relaxed);
      m_status.bakedLightTexels = m_work->bakedLightTexels.load(std::memory_order_relaxed);
      m_status.truncatedLightTexels = m_work->truncatedLightTexels.load(std::memory_order_relaxed);
      m_status.bakedLightCount = static_cast<uint32_t>(m_prepared->scene->lights.size());
      m_status.extractionSeconds = m_prepared->extractionSeconds;
      m_status.prepareSeconds = m_prepared->prepareSeconds;
      m_status.bakeSeconds = m_work->bakeSeconds;
      m_status.minAO = m_work->minAO;
      m_status.meanAO = m_work->meanAO;
      m_status.maxAO = m_work->maxAO;
   }
   PLOGI << "Bake environment data complete: " << m_work->receiverTexels.load(std::memory_order_relaxed) << " receiver texels, " << m_work->emittedRays.load(std::memory_order_relaxed)
         << " rays, " << m_work->bakeSeconds << " s, mean AO " << m_work->meanAO;
}

void BakeRuntime::Update(PinTable *table, const bool requested)
{
   if (!requested || table == nullptr)
      return;

   if (m_state == State::Idle && !m_dirty)
   {
      // Initial bake of the session
      m_dirty = true;
      m_dirtyStart = Clock::now();
      m_state = State::Debounce;
      m_stateStart = Clock::now();
   }

   // While a revalidation is debouncing or being classified, publishing is frozen (a completed bake keeps
   // being displayed unchanged) until BeginPrepare decides what the edit actually affects. The in-flight
   // generation itself keeps computing: most edit bursts end with unchanged or compatible inputs, in which
   // case it is still the right bake (see the in-flight key match in BeginPrepare).
   if (m_dirty)
   {
      if (SecondsSince(m_dirtyStart) < 0.5)
         return;
      BeginPrepare(table);
      if (m_state != State::Preparing)
         return; // Unchanged-input no-op or extraction failure: nothing in flight to update
   }

   switch (m_state)
   {
   case State::Idle:
   case State::Debounce:
      break;
   case State::Preparing:
      if (m_prepared != nullptr && m_prepared->done.load(std::memory_order_acquire))
         PublishPreparedData();
      else if (m_prepared != nullptr)
      {
         const std::lock_guard lock(m_statusMutex);
         m_status.progress = clamp(m_prepared->prepareProgress.load(std::memory_order_relaxed), 0.f, 1.f);
      }
      break;
   case State::Baking:
      if (m_work == nullptr)
      {
         m_state = State::Error;
         break;
      }
      UpdatePreview(false);
      if (m_work->finalDone.load(std::memory_order_acquire) && m_work->directDone.load(std::memory_order_acquire))
         PublishCompletedBake();
#if defined(ENABLE_BGFX)
      else if (m_work->gpuState != nullptr && !m_work->gpuFallbackStarted.load(std::memory_order_relaxed))
      {
         BakeGpuBake::State &gpu = *m_work->gpuState;
         if (gpu.failed.load(std::memory_order_acquire) && !m_work->gpuFallbackStarted.load(std::memory_order_relaxed))
         {
            // GPU execution failed (resource creation, caps loss, ...): restart on the CPU
            // reference engine, which shares no state with the GPU path
            m_work->gpuFallbackStarted.store(true, std::memory_order_relaxed);
            PLOGW << "GPU bake failed (" << gpu.error << "): restarting on the CPU engine";
            BakeGpuBake::Cleanup(m_renderDevice, m_work->gpuState);
            EnqueueCpuBakeTasks(m_pool.get(), m_work, m_cancel, m_prepared->uv.height);
            EnqueueCpuDirectBakeTasks(m_pool.get(), m_work, m_cancel, m_prepared->uv.height);
         }
         else if (gpu.readbackReady.load(std::memory_order_acquire) && !m_work->gpuFinishQueued.exchange(true, std::memory_order_acq_rel))
         {
            // Post-process on a worker thread: denoising is too heavy for the game thread
            std::shared_ptr<BakeWork> work = m_work;
            std::shared_ptr<std::atomic<bool>> cancel = m_cancel;
            m_pool->enqueue(
               [work, cancel]() mutable
               {
                  try
                  {
                     FinishGpuBake(work);
                  }
                  catch (const std::exception &e)
                  {
                     FailBake(work, cancel, e.what());
                  }
                  catch (...)
                  {
                     FailBake(work, cancel, "GPU bake finalization failed"s);
                  }
               });
         }
         if (gpu.directReadbackReady.load(std::memory_order_acquire) && gpu.directLightCount != 0 && !m_work->gpuDirectFinishQueued.exchange(true, std::memory_order_acq_rel))
         {
            // Decode and post-process the direct-light atlases on a worker thread as well
            std::shared_ptr<BakeWork> work = m_work;
            std::shared_ptr<std::atomic<bool>> cancel = m_cancel;
            m_pool->enqueue(
               [work, cancel]() mutable
               {
                  try
                  {
                     FinishGpuDirectBake(work);
                  }
                  catch (const std::exception &e)
                  {
                     FailBake(work, cancel, e.what());
                  }
                  catch (...)
                  {
                     FailBake(work, cancel, "GPU direct-light bake finalization failed"s);
                  }
               });
         }
         const std::lock_guard lock(m_statusMutex);
         const float environmentProgress = clamp(static_cast<float>(gpu.chunksDispatched.load(std::memory_order_relaxed)) / static_cast<float>(kSampleChunks), 0.f, 1.f);
         const float directProgress
            = gpu.directLightCount == 0 ? 1.f : clamp(static_cast<float>(gpu.directRowsDispatched.load(std::memory_order_relaxed)) / static_cast<float>(max(1u, gpu.height)), 0.f, 1.f);
         m_status.progress
            = gpu.readbackReady.load(std::memory_order_relaxed) && gpu.directReadbackReady.load(std::memory_order_relaxed) ? 0.99f : 0.5f * (environmentProgress + directProgress);
         m_status.bakeSeconds = SecondsSince(m_bakeStart);
      }
#endif
      else
      {
         const std::lock_guard lock(m_statusMutex);
         const uint32_t totalTasks = m_work->totalTasks + m_work->directTotalTasks;
         const uint32_t completedTasks = m_work->tasksCompleted.load(std::memory_order_relaxed) + m_work->directTasksCompleted.load(std::memory_order_relaxed);
         m_status.progress = totalTasks != 0 ? static_cast<float>(completedTasks) / static_cast<float>(totalTasks) : 0.f;
         m_status.receiverTexels = m_work->receiverTexels.load(std::memory_order_relaxed);
         m_status.emittedRays = m_work->emittedRays.load(std::memory_order_relaxed);
         m_status.directLightRays = m_work->directLightRays.load(std::memory_order_relaxed);
         m_status.bakeSeconds = SecondsSince(m_bakeStart);
      }
      break;
   case State::Complete:
   case State::Error: break;
   }
}

void BakeRuntime::Render(RenderDevice *renderDevice, const OverlayMode mode, const int bakeLightIndex)
{
#if defined(ENABLE_BGFX)
   const bool directOverlay = mode == OverlayMode::DirectLightVisibility || mode == OverlayMode::DirectLightSlots;
   bool hasNeededData = m_aoSampler != nullptr;
   if (mode == OverlayMode::UV)
      hasNeededData = m_uvSampler != nullptr;
   else if (directOverlay)
      hasNeededData = m_lightIndexSampler != nullptr && m_lightVisibilitySampler != nullptr;
   if (mode == OverlayMode::None || renderDevice == nullptr || m_meshBuffer == nullptr || !hasNeededData || (m_state != State::Baking && m_state != State::Complete))
      return;

   renderDevice->ResetRenderState();
   renderDevice->SetRenderState(RenderState::CULLMODE, RenderState::CULL_NONE);
   renderDevice->SetRenderState(RenderState::ZENABLE, RenderState::RS_TRUE);
   renderDevice->SetRenderState(RenderState::ZWRITEENABLE, RenderState::RS_FALSE);
   renderDevice->SetRenderState(RenderState::ZFUNC, RenderState::Z_LESSEQUAL);
   renderDevice->SetRenderState(RenderState::ALPHABLENDENABLE, RenderState::RS_FALSE);
   ShaderTechnique technique = ShaderTechnique::bake_ao;
   if (mode == OverlayMode::UV)
      technique = ShaderTechnique::bake_uv;
   else if (mode == OverlayMode::BentNormal)
      technique = ShaderTechnique::bake_bent_normal;
   else if (mode == OverlayMode::DirectLightVisibility)
      technique = ShaderTechnique::bake_direct_light;
   else if (mode == OverlayMode::DirectLightSlots)
      technique = ShaderTechnique::bake_direct_slots;

   Shader *const shader = renderDevice->m_basicShader;
   shader->SetTechnique(technique);
   shader->SetVector(ShaderUniform::u_bakeParams, 0.f, 0.00004f, static_cast<float>(max(0, bakeLightIndex) + 1), 0.f);
   const float atlasWidth = m_lightIndexSampler != nullptr ? static_cast<float>(m_lightIndexSampler->GetWidth()) : 0.f;
   const float atlasHeight = m_lightIndexSampler != nullptr ? static_cast<float>(m_lightIndexSampler->GetHeight()) : 0.f;
   shader->SetVector(ShaderUniform::u_bakeLightParams, 4.f, directOverlay ? 1.f : 0.f, atlasWidth, atlasHeight);
   const std::shared_ptr<Sampler> atlas = mode == OverlayMode::UV ? m_uvSampler : m_aoSampler;
   if (atlas != nullptr)
      shader->SetTexture(ShaderUniform::tex_bake_atlas, atlas, SamplerFilter::SF_BILINEAR, SamplerAddressMode::SA_CLAMP, SamplerAddressMode::SA_CLAMP);
   if (directOverlay)
   {
      shader->SetTexture(ShaderUniform::tex_bake_light_indices, m_lightIndexSampler);
      shader->SetTexture(ShaderUniform::tex_bake_light_occlusion, m_lightVisibilitySampler);
   }
   static constexpr Vertex3Ds center(0.f, 0.f, 0.f);
   renderDevice->DrawMesh(shader, false, center, 0.f, m_meshBuffer, RenderDevice::TRIANGLELIST, 0, m_meshBuffer->m_ib->m_count);
   shader->SetTextureNull(ShaderUniform::tex_bake_atlas);
   shader->SetTextureNull(ShaderUniform::tex_bake_light_indices);
   shader->SetTextureNull(ShaderUniform::tex_bake_light_occlusion);
#endif
}

BakeRuntime::Status BakeRuntime::GetStatus() const
{
   const std::lock_guard lock(m_statusMutex);
   Status status = m_status;
   status.revalidationPending = m_dirty;
   return status;
}

std::shared_ptr<Sampler> BakeRuntime::GetLightAssignmentSampler()
{
#if defined(ENABLE_BGFX)
   if (m_lightAssignmentSampler == nullptr && m_state == State::Complete && m_prepared != nullptr && m_work != nullptr)
   {
      const uint32_t width = m_prepared->uv.width;
      const uint32_t height = m_prepared->uv.height;
      const size_t pixelCount = static_cast<size_t>(width) * height;
      if (m_work->directLightIndices.size() >= pixelCount * 4)
      {
         std::shared_ptr<BaseTexture> texture = BaseTexture::Create(width, height, BaseTexture::RGBA);
         if (texture != nullptr)
         {
            EncodeLightAssignmentPreview(m_work->directLightIndices.data(), pixelCount, static_cast<uint8_t *>(texture->data()));
            texture->SetName("BakeAO.LightAssignment"s);
            texture->SetIsOpaque(true);
            m_lightAssignmentSampler = std::make_shared<Sampler>(m_renderDevice, "BakeAO.LightAssignment"s, texture, true);
         }
      }
   }
#endif
   return m_lightAssignmentSampler;
}

std::shared_ptr<MeshBuffer> BakeRuntime::GetBakeRenderMesh(const IEditable *owner, const int submeshOrdinal) const
{
   if (m_state != State::Complete)
      return nullptr;
   const auto it = m_renderMeshLookup.find(std::make_pair(owner, submeshOrdinal));
   return it != m_renderMeshLookup.end() ? m_renderMeshes[it->second].mesh : nullptr;
}

const Matrix3D *BakeRuntime::GetBakeNormalMatrix(const MeshBuffer *mesh) const
{
   const auto it = m_renderMeshByBuffer.find(mesh);
   return it != m_renderMeshByBuffer.end() ? &m_renderMeshes[it->second].invSpaceTransform : nullptr;
}

int BakeRuntime::GetBakeLightIndex(const IEditable *owner, const Vertex3Ds *currentPos) const
{
   if (m_state != State::Complete || owner == nullptr)
      return -1;
   const auto it = m_lightLookup.find(owner);
   if (it == m_lightLookup.end())
      return -1;
   const int index = it->second;
   if (currentPos != nullptr)
   {
      const BakeScene::LightEntry &light = m_prepared->scene->lights[index];
      const float dx = currentPos->x - light.posX;
      const float dy = currentPos->y - light.posY;
      const float dz = currentPos->z - light.posZ;
      if (dx * dx + dy * dy + dz * dz > 1e-4f)
         return -1;
   }
   return index;
}
