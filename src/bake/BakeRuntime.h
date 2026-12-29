// license:GPLv3+

#pragma once

#include <functional>
#include <map>
#include <unordered_map>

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
      DirectLightVisibility,
      DirectLightSlots,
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
      uint64_t directLightRays = 0;
      uint64_t bakedLightTexels = 0;
      uint64_t truncatedLightTexels = 0;
      uint32_t bakedLightCount = 0;
      uint32_t invalidVertexCount = 0; // Degenerate/invalid input vertices excluded from the bake (see BakeUvLayout)
      std::shared_ptr<const vector<string>> bakedLightNames = std::make_shared<const vector<string>>();
      double extractionSeconds = 0.0;
      double prepareSeconds = 0.0;
      double bakeSeconds = 0.0;
      float minAO = 1.f;
      float meanAO = 1.f;
      float maxAO = 1.f;
      string error;
      bool revalidationPending = false; // an invalidation is debouncing/being classified (see Invalidate)
      bool atlasReused = false; // the in-flight generation reuses the previous atlas and only rebakes lighting
   };

   explicit BakeRuntime(RenderDevice *renderDevice);
   ~BakeRuntime();

   BakeRuntime(const BakeRuntime &) = delete;
   BakeRuntime &operator=(const BakeRuntime &) = delete;

   // Static scene content may have changed: schedule a lazy revalidation. The current generation keeps being
   // displayed until revalidation confirms what actually changed, by hashing the re-extracted scene: if no
   // bake input changed the published bake is kept as-is (zero work), if only positions changed the atlas
   // (xatlas charting/packing, mesh copies) is reused and only the raytracing is redone.
   void Invalidate(bool force = false); // force bypasses the unchanged-input shortcut (manual rebuild, bake setting changes)
   // Optional bracket around scene extraction, e.g. so an editor can temporarily restore the authored part
   // visibility that its display overrides hide in the part data (see EditorUI visibility overrides)
   void SetExtractionBracket(std::function<void()> begin, std::function<void()> end)
   {
      m_extractionBegin = std::move(begin);
      m_extractionEnd = std::move(end);
   }
   void CancelInFlight(); // Request prompt cancellation without releasing published data (used during application shutdown)
   void Reset(); // Table/session changed: cancel and release all bake data
   // Synchronously extract the current static scene and start its asynchronous preparation, bypassing the edit
   // debounce. Used by startup once the script has initialized the table's rest state; no-op while a bake is active.
   void BeginPrepare(PinTable *table);
   void Update(PinTable *table, bool requested);
   void Render(RenderDevice *renderDevice, OverlayMode mode, int bakeLightIndex);

   Status GetStatus() const;
   bool HasMesh() const { return m_meshBuffer != nullptr; }
   std::shared_ptr<Sampler> GetAOSampler() const { return m_aoSampler; }
   std::shared_ptr<Sampler> GetUvSampler() const { return m_uvSampler; }
   std::shared_ptr<Sampler> GetLightIndexSampler() const { return m_lightIndexSampler; }
   std::shared_ptr<Sampler> GetLightVisibilitySampler() const { return m_lightVisibilitySampler; }
   std::shared_ptr<Sampler> GetLightAssignmentSampler();
   // BakeScene light index for a static PBR light owner, or -1 when it is absent from the published
   // bake. When currentPos is supplied, a moved light is detached instead of using a stale shadow.
   int GetBakeLightIndex(const IEditable *owner, const Vertex3Ds *currentPos = nullptr) const;

   // Bake-aware render mesh copies. Once the bake is complete, baked parts bind these instead of
   // their original render mesh: same geometry in the same render space, but with xatlas seam
   // duplication applied and the bake atlas UV in a second UV channel.
   std::shared_ptr<MeshBuffer> GetBakeRenderMesh(const IEditable *owner, int submeshOrdinal) const;
   // Playfield-to-shading-frame conversion matrix of a bake-aware render mesh copy (nullptr if
   // the mesh is not a bake copy). Direction vectors transformed with it must be renormalized.
   const Matrix3D *GetBakeNormalMatrix(const MeshBuffer *mesh) const;

   // Opaque implementation data shared with the runtime's internal worker helpers.
   struct PreparedData;
   struct BakeWork;

private:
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
   std::shared_ptr<Sampler> m_lightIndexSampler;
   std::shared_ptr<Sampler> m_lightVisibilitySampler;
   std::shared_ptr<Sampler> m_lightAssignmentSampler;
   std::unordered_map<const IEditable *, int> m_lightLookup;

   struct BakeRenderMeshEntry
   {
      const IEditable *owner = nullptr;
      int submeshOrdinal = 0;
      std::shared_ptr<MeshBuffer> mesh;
      Matrix3D invSpaceTransform;
   };
   // Copies built when prepared data is published, activated only when the bake completes.
   vector<BakeRenderMeshEntry> m_pendingRenderMeshes;
   vector<BakeRenderMeshEntry> m_renderMeshes;
   // (owner pointer, ordinal) pair. A pair is used instead of bit-packing the pointer: object
   // alignment is not part of the owner contract and must not affect lookup correctness.
   std::map<std::pair<const IEditable *, int>, size_t> m_renderMeshLookup;
   std::unordered_map<const MeshBuffer *, size_t> m_renderMeshByBuffer;

   std::chrono::steady_clock::time_point m_stateStart = std::chrono::steady_clock::now();
   std::chrono::steady_clock::time_point m_bakeStart;
   std::chrono::steady_clock::time_point m_lastPreview = std::chrono::steady_clock::time_point::min();
   bool m_finalPublished = false;

   // Lazy revalidation (see Invalidate): while dirty, the in-flight generation is cancelled but nothing is
   // released; the re-extracted scene content hashes decide what must actually be redone.
   bool m_dirty = false;
   bool m_dirtyForce = false;
   std::chrono::steady_clock::time_point m_dirtyStart = std::chrono::steady_clock::now();
   std::function<void()> m_extractionBegin, m_extractionEnd;
   // Last generation whose UV preparation fully completed, kept as the reuse candidate for later
   // revalidations independently of the in-flight generation (which is incomplete by definition). Without
   // it, edits chained while a rebake is still in flight would lose the atlas and fully reprepare.
   std::shared_ptr<PreparedData> m_lastSuccessfulPrepare;
   // Content hashes of the generation whose bake is currently published (Complete state). 0 means none.
   uint64_t m_publishedBakeKey = 0;
   uint64_t m_publishedAtlasKey = 0;
   // Atlas key the current bake-aware render mesh copies were built from (0 means none valid). Since the
   // copies only depend on render-space geometry and the atlas UVs, they survive position-only changes.
   uint64_t m_meshCopiesAtlasKey = 0;

   mutable std::mutex m_statusMutex;
   Status m_status;
};
