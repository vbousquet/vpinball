// license:GPLv3+

#pragma once

#include "bake/BakeScene.h"

// Shared receiver-space bake UV layout. Logical parts are added as separate xatlas meshes so
// charts never merge across part boundaries, while packing remains one shared atlas. UVs are in
// pixel units (xatlas convention); GPU vertices normalize them only when uploaded.
struct BakeUvOptions
{
   float texelsPerUnit = 0.25f; // 1 texel per 4 VP units
   uint32_t padding = 2;
   // The bake atlas is never block compressed; alignment only inflates chart placement, wasting
   // space and forcing a lower texel density to fit the dimension budget.
   bool blockAlign = false;
   // When non-zero, packing is retried with a reduced texel density (at most maxAttempts times)
   // until the atlas fits this dimension. Chart computation is density-independent, so retries
   // only repeat the much cheaper packing step.
   uint32_t maxDimension = 0;
   int maxAttempts = 5;
   // Upper bound of the adaptive density increase. When packing leaves headroom in the dimension
   // budget, packing is retried at an increased texel density (up to this bound) so that shadow
   // detail scales with the available atlas resolution instead of staying fixed at the request.
   // Zero disables the increase: the requested density is the exact target.
   float maxTexelsPerUnit = 0.f;
   // Importance-weighted density allocation: receiver triangles are bucketed into density tiers by
   // visual importance (surface orientation, light coverage, large horizontal playfield-like
   // receivers) and each tier is charted at a different effective density, redistributing the
   // texel budget toward the surfaces where sharp shadows are visible. The mean density over the
   // receiver surface is preserved by construction, so this reallocates instead of inflating.
   bool importanceWeighting = true;
   // Chart generation control (xatlas ChartOptions). When true, charts are forced to split along
   // the authored texture UV seams; those seams exist for tiling base textures and usually have
   // nothing to do with lighting continuity, so respecting them fragments the bake atlas into
   // many micro-charts whose fixed padding borders dominate the atlas area and force the density
   // reduction retries. Geometric charting (false) merges along shape continuity instead, which
   // halves the waste on dense tables and gives better lightmap seams, at the price of the more
   // expensive xatlas chart analysis.
   bool useInputMeshUvs = false;
};

struct BakeUvVertex
{
   float x = 0.f, y = 0.f, z = 0.f;
   float nx = 0.f, ny = 0.f, nz = 1.f;
   float u = 0.f, v = 0.f; // bake UV in pixel units
   float tu = 0.f, tv = 0.f; // source mesh texture UV (transmission tint sampling)
   uint32_t sourceVertex = 0;
   int32_t chartIndex = -1;
};

struct BakeUvMesh
{
   string name;
   uint32_t stableKey = 0;
   uint32_t firstVertex = 0;
   uint32_t vertexCount = 0;
   uint32_t firstIndex = 0;
   uint32_t indexCount = 0;
   uint32_t chartCount = 0;
   vector<uint32_t> spanIndices; // indices into BakeScene::parts merged in this logical receiver mesh
};

struct BakeUvLayout
{
   bool success = false;
   string error;
   uint32_t width = 0;
   uint32_t height = 0;
   uint32_t chartCount = 0;
   float requestedTexelsPerUnit = 0.f;
   float texelsPerUnit = 0.f;
   float utilization = 0.f;
   // Vertices xatlas excluded from charting because their faces are invalid (degenerate indices,
   // zero-length edges, zero-area triangles, NaN attributes). They are tolerated and collapsed
   // onto the atlas border instead of failing the bake; a non-zero count indicates input geometry
   // that should ideally be fixed at the source.
   uint32_t invalidVertexCount = 0;

   vector<BakeUvVertex> vertices;
   vector<uint32_t> indices;
   vector<uint32_t> triMeshIndex; // per output triangle, index into meshes
   vector<uint32_t> triSourceTriangle; // per output triangle, index into BakeScene triangle array
   vector<uint32_t> triScenePartIndex; // per output triangle, index into BakeScene::parts
   vector<BakeUvMesh> meshes;
};

namespace BakeUV
{

BakeUvLayout Generate(
   const BakeScene &scene, const BakeUvOptions &options = BakeUvOptions(), const std::shared_ptr<std::atomic<bool>> &cancel = nullptr, std::atomic<float> *progress = nullptr);

} // namespace BakeUV
