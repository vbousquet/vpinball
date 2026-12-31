// license:GPLv3+

#include "core/stdafx.h"
#include "bake/BakeUV.h"

#include "unordered_dense.h"
#include "xatlas/xatlas.h"

namespace
{

struct ReceiverInput
{
   uint32_t stableKey = 0;
   string name;
   vector<uint32_t> spanIndices;
   vector<uint32_t> sceneTriangles;
   // Importance tier density scale: input positions are uniformly scaled by this factor for xatlas,
   // which scales chart texel density by the same factor (positions are interpolated back from the
   // unscaled scene vertices, so only chart sizing is affected).
   float densityScale = 1.f;
   vector<Vertex3D_NoTex2> scaledVertices;

   vector<Vertex3D_NoTex2> compactVertices;
   vector<uint32_t> compactIndices;
   vector<uint32_t> compactToScene;
   vector<uint32_t> compactTriangles;
};

} // namespace

BakeUvLayout BakeUV::Generate(const BakeScene &scene, const BakeUvOptions &options, const std::shared_ptr<std::atomic<bool>> &cancel, std::atomic<float> *progress)
{
   BakeUvLayout result;
   result.requestedTexelsPerUnit = options.texelsPerUnit;

   // Group spans by logical part key. Split spans of one part (surface top/side, light socket/bulb,
   // bumper base/cap, ...) share one xatlas mesh while unrelated parts cannot stitch together.
   vector<ReceiverInput> inputs;
   for (uint32_t partIndex = 0; partIndex < scene.parts.size(); partIndex++)
   {
      const BakeScene::PartSpan &span = scene.parts[partIndex];
      if (!span.receiver || span.indexCount < 3)
         continue;
      size_t inputIndex = inputs.size();
      for (size_t i = 0; i < inputs.size(); i++)
         if (inputs[i].stableKey == span.stableKey)
         {
            inputIndex = i;
            break;
         }
      if (inputIndex == inputs.size())
      {
         ReceiverInput input;
         input.stableKey = span.stableKey;
         input.name = span.name;
         inputs.push_back(std::move(input));
      }
      ReceiverInput &input = inputs[inputIndex];
      input.spanIndices.push_back(partIndex);
      for (uint32_t index = span.firstIndex; index < span.firstIndex + span.indexCount; index += 3)
         input.sceneTriangles.push_back(index / 3);
   }

   if (inputs.empty())
   {
      result.error = "no receiver geometry";
      return result;
   }

   if (options.importanceWeighting)
   {
      // Importance-weighted density allocation. Each receiver triangle is assigned to one of three
      // density tiers (x0.5/x1/x2, a 1:4 ratio bounded so that resolution transitions across part
      // boundaries stay limited) from factors estimating how much sharp shadow detail it carries:
      // - orientation: upward facing surfaces receive shadows from every occluder above them, while
      //   vertical ones only collect grazing projections and downward ones almost none;
      // - light coverage: triangles outside every light range receive no direct shadow at all;
      // - large horizontal receivers near playfield level are where the eye and the balls are. The
      //   boost is purely geometric rather than part-based, so it applies equally to a playfield
      //   surface, a primitive implementing one, or a lower/upper playfield level; the decay with
      //   height is slow on purpose so parallel levels are barely degraded.
      // Weights are normalized to a unit area-weighted mean, so the tiers reallocate the existing
      // texel budget instead of inflating it (the pack retry loop absorbs the residual drift).
      const uint32_t sceneTriCount = static_cast<uint32_t>(scene.indices.size() / 3);
      vector<float> triWeights(sceneTriCount, 1.f);
      vector<float> triAreas(sceneTriCount, 0.f);
      double weightAreaSum = 0.0;
      double totalArea = 0.0;
      for (const ReceiverInput &input : inputs)
         for (const uint32_t tri : input.sceneTriangles)
         {
            const Vertex3D_NoTex2 &v0 = scene.vertices[scene.indices[tri * 3 + 0]];
            const Vertex3D_NoTex2 &v1 = scene.vertices[scene.indices[tri * 3 + 1]];
            const Vertex3D_NoTex2 &v2 = scene.vertices[scene.indices[tri * 3 + 2]];
            const float e1x = v1.x - v0.x, e1y = v1.y - v0.y, e1z = v1.z - v0.z;
            const float e2x = v2.x - v0.x, e2y = v2.y - v0.y, e2z = v2.z - v0.z;
            float nx = e1y * e2z - e1z * e2y;
            float ny = e1z * e2x - e1x * e2z;
            float nz = e1x * e2y - e1y * e2x;
            const float crossLen = sqrtf(nx * nx + ny * ny + nz * nz);
            if (crossLen < 1e-9f)
               continue;
            const float area = 0.5f * crossLen;
            // Orient the geometric normal consistently with the authored vertex normals: winding is
            // not uniform across parts, while the visible face side is.
            const float vertexNx = v0.nx + v1.nx + v2.nx;
            const float vertexNy = v0.ny + v1.ny + v2.ny;
            const float vertexNz = v0.nz + v1.nz + v2.nz;
            if (nx * vertexNx + ny * vertexNy + nz * vertexNz < 0.f)
               nz = -nz;
            const float up = nz / crossLen;
            const float cx = (v0.x + v1.x + v2.x) / 3.f;
            const float cy = (v0.y + v1.y + v2.y) / 3.f;
            const float cz = (v0.z + v1.z + v2.z) / 3.f;
            const float wOrient = up >= 0.f ? 0.55f + 0.45f * up : 0.55f + 0.25f * up;
            bool lit = scene.lights.empty();
            for (const BakeScene::LightEntry &light : scene.lights)
            {
               const float dx = cx - light.posX, dy = cy - light.posY, dz = cz - light.posZ;
               if (dx * dx + dy * dy + dz * dz < light.falloff * light.falloff)
               {
                  lit = true;
                  break;
               }
            }
            const float wLight = lit ? 1.f : 0.35f;
            const float wFlat = up > 0.7f ? 1.f + 1.f / (1.f + max(cz, 0.f) * 0.01f) : 1.f;
            const float weight = wOrient * wLight * wFlat;
            triWeights[tri] = weight;
            triAreas[tri] = area;
            weightAreaSum += static_cast<double>(weight) * area;
            totalArea += area;
         }
      if (totalArea > 0.0)
      {
         const float meanWeight = static_cast<float>(weightAreaSum / totalArea);
         if (meanWeight > 1e-6f)
         {
            constexpr float kTierScale[3] = { 0.5f, 1.f, 2.f };
            // Tier quantization shifts the mean density away from the raw weight mean; the residual
            // drift is small for real weight distributions (most area lands in the middle tier) and
            // is absorbed by the pack retry loop, which remains the final budget arbiter.
            vector<int> triTiers(sceneTriCount, 1);
            for (const ReceiverInput &input : inputs)
               for (const uint32_t tri : input.sceneTriangles)
               {
                  if (triAreas[tri] <= 0.f)
                     continue;
                  const float w = clamp(triWeights[tri] / meanWeight, 0.5f, 2.f);
                  triTiers[tri] = w < 0.7071f ? 0 : w < 1.4142f ? 1 : 2;
               }
            vector<ReceiverInput> splitInputs;
            for (ReceiverInput &input : inputs)
            {
               float tierArea[3] = { 0.f, 0.f, 0.f };
               vector<int> tiers(input.sceneTriangles.size(), 1);
               for (size_t i = 0; i < input.sceneTriangles.size(); i++)
               {
                  const uint32_t tri = input.sceneTriangles[i];
                  tiers[i] = triTiers[tri];
                  tierArea[tiers[i]] += triAreas[tri];
               }
               // Tiers covering a negligible share of the part are merged into the dominant one:
               // each split multiplies chart count and padding waste, which must pay for itself.
               const float partArea = tierArea[0] + tierArea[1] + tierArea[2];
               int dominant = 1;
               for (int t = 0; t < 3; t++)
                  if (tierArea[t] > tierArea[dominant])
                     dominant = t;
               if (partArea > 0.f)
                  for (size_t i = 0; i < tiers.size(); i++)
                     if (tiers[i] != dominant && tierArea[tiers[i]] < 0.1f * partArea)
                        tiers[i] = dominant;
               for (int t = 0; t < 3; t++)
               {
                  vector<uint32_t> tierTriangles;
                  for (size_t i = 0; i < tiers.size(); i++)
                     if (tiers[i] == t)
                        tierTriangles.push_back(input.sceneTriangles[i]);
                  if (tierTriangles.empty())
                     continue;
                  ReceiverInput split;
                  split.stableKey = input.stableKey;
                  split.name = input.name;
                  split.spanIndices = input.spanIndices;
                  split.sceneTriangles = std::move(tierTriangles);
                  split.densityScale = kTierScale[t];
                  splitInputs.push_back(std::move(split));
               }
            }
            inputs = std::move(splitInputs);
         }
      }
   }

   xatlas::Atlas *atlas = xatlas::Create();
   struct ProgressContext
   {
      std::shared_ptr<std::atomic<bool>> cancel;
      std::atomic<float> *progress = nullptr;
   } progressContext { cancel, progress };
   xatlas::SetProgressCallback(
      atlas,
      [](const xatlas::ProgressCategory category, const int categoryProgress, void *userData)
      {
         const ProgressContext *context = static_cast<const ProgressContext *>(userData);
         if (context->cancel != nullptr && context->cancel->load(std::memory_order_acquire))
            return false;
         if (context->progress != nullptr)
         {
            float begin = 0.f;
            float end = 1.f;
            switch (category)
            {
            case xatlas::ProgressCategory::AddMesh:
               begin = 0.f;
               end = 0.08f;
               break;
            case xatlas::ProgressCategory::ComputeCharts:
               begin = 0.08f;
               end = 0.78f;
               break;
            case xatlas::ProgressCategory::PackCharts:
               begin = 0.78f;
               end = 0.93f;
               break;
            case xatlas::ProgressCategory::BuildOutputMeshes:
               begin = 0.93f;
               end = 1.f;
               break;
            }
            // Packing may run several times when the density is reduced to fit the atlas budget;
            // keep the reported progress monotonic so retries never jump backwards.
            const float value = begin + (end - begin) * clamp(categoryProgress, 0, 100) * 0.01f;
            float current = context->progress->load(std::memory_order_relaxed);
            while (value > current && !context->progress->compare_exchange_weak(current, value, std::memory_order_relaxed))
               ;
         }
         return true;
      },
      &progressContext);
   bool addFailed = false;
   string addError;
   for (ReceiverInput &input : inputs)
   {
      ankerl::unordered_dense::map<uint32_t, uint32_t> remap;
      remap.reserve(input.sceneTriangles.size() * 3);
      input.compactIndices.reserve(input.sceneTriangles.size() * 3);
      for (const uint32_t sceneTriangle : input.sceneTriangles)
      {
         input.compactTriangles.push_back(sceneTriangle);
         for (int corner = 0; corner < 3; corner++)
         {
            const uint32_t sceneIndex = scene.indices[3 * sceneTriangle + corner];
            const auto it = remap.find(sceneIndex);
            if (it == remap.end())
            {
               const uint32_t compactIndex = static_cast<uint32_t>(input.compactVertices.size());
               input.compactVertices.push_back(scene.vertices[sceneIndex]);
               input.compactToScene.push_back(sceneIndex);
               remap[sceneIndex] = compactIndex;
               input.compactIndices.push_back(compactIndex);
            }
            else
               input.compactIndices.push_back(it->second);
         }
      }

      // Density tier scaling: xatlas sizes charts from the input geometry, so uniformly scaled
      // positions scale the chart texel density by the same factor. Only the declaration sees the
      // scaled copy; output positions are interpolated back from the unscaled scene vertices.
      const Vertex3D_NoTex2 *positionData = input.compactVertices.data();
      if (input.densityScale != 1.f)
      {
         input.scaledVertices = input.compactVertices;
         for (Vertex3D_NoTex2 &v : input.scaledVertices)
         {
            v.x *= input.densityScale;
            v.y *= input.densityScale;
            v.z *= input.densityScale;
         }
         positionData = input.scaledVertices.data();
      }

      xatlas::MeshDecl decl;
      decl.vertexCount = static_cast<uint32_t>(input.compactVertices.size());
      decl.vertexPositionData = positionData;
      decl.vertexPositionStride = sizeof(Vertex3D_NoTex2);
      decl.vertexNormalData = reinterpret_cast<const uint8_t *>(input.compactVertices.data()) + 3 * sizeof(float);
      decl.vertexNormalStride = sizeof(Vertex3D_NoTex2);
      decl.vertexUvData = reinterpret_cast<const uint8_t *>(input.compactVertices.data()) + 6 * sizeof(float);
      decl.vertexUvStride = sizeof(Vertex3D_NoTex2);
      decl.indexData = input.compactIndices.data();
      decl.indexCount = static_cast<uint32_t>(input.compactIndices.size());
      decl.indexFormat = xatlas::IndexFormat::UInt32;
      const xatlas::AddMeshError error = xatlas::AddMesh(atlas, decl, static_cast<uint32_t>(inputs.size()));
      if (error != xatlas::AddMeshError::Success)
      {
         addFailed = true;
         addError = std::format("xatlas AddMesh failed for '{}': {}", input.name, xatlas::StringForEnum(error));
         break;
      }
   }

   if (!addFailed)
   {
      xatlas::ChartOptions chartOptions;
      chartOptions.useInputMeshUvs = options.useInputMeshUvs;
      // Texture UVs are only seams for the bake chart generator. They frequently use arbitrary
      // scales, mirroring or extreme anisotropy; preserving their exact parameterization would
      // make bake texel density non-uniform and produce very sparse chart images.
      chartOptions.parameterizeInputMeshUvs = true;
      xatlas::ComputeCharts(atlas, chartOptions);
      if (cancel != nullptr && cancel->load(std::memory_order_acquire))
      {
         result.error = "bake UV generation cancelled";
         xatlas::Destroy(atlas);
         return result;
      }

      // Pack, retrying with a reduced texel density when the atlas exceeds the dimension budget.
      // Chart computation above is density-independent and by far the most expensive step, while
      // PackCharts may be called repeatedly on the same charts, so retries are comparatively cheap.
      xatlas::PackOptions packOptions;
      packOptions.texelsPerUnit = options.texelsPerUnit;
      packOptions.padding = options.padding;
      packOptions.bilinear = true;
      packOptions.blockAlign = options.blockAlign;
      packOptions.bruteForce = false;
      // When non-zero, packing may also grow the texel density toward this bound to use the
      // dimension budget: shadow detail is limited by the texel pitch, so an atlas that fits with
      // headroom is wasted precision. The increase targets a slightly emptier atlas than the
      // reduction to avoid oscillating across the budget boundary.
      const float densityCeiling = options.maxTexelsPerUnit > 0.f ? options.maxTexelsPerUnit : options.texelsPerUnit;
      for (int attempt = 0; attempt < max(1, options.maxAttempts); attempt++)
      {
         xatlas::PackCharts(atlas, packOptions);
         if (cancel != nullptr && cancel->load(std::memory_order_acquire))
         {
            result.error = "bake UV generation cancelled";
            xatlas::Destroy(atlas);
            return result;
         }
         if (options.maxDimension == 0 || attempt + 1 >= max(1, options.maxAttempts))
            break;
         const uint32_t dim = max(atlas->width, atlas->height);
         if (dim > options.maxDimension)
         {
            PLOGI << "Bake UV attempt " << (attempt + 1) << " produced a " << atlas->width << 'x' << atlas->height << " atlas (" << atlas->chartCount << " charts, utilization "
                  << (atlas->atlasCount > 0 && atlas->utilization != nullptr ? atlas->utilization[0] : 0.f) << ") exceeding the " << options.maxDimension << " texel limit";
            // Chart images scale with the texel density but their fixed padding border does not, so
            // atlas dimensions shrink sub-linearly in texelsPerUnit. Correcting with the empirically
            // measured exponent (~0.55 for fragmented receiver meshes) converges in one or two retries
            // where a linear correction would need twice as many.
            const float scale = static_cast<float>(options.maxDimension) * 0.92f / static_cast<float>(dim);
            packOptions.texelsPerUnit *= clamp(powf(scale, 1.8f), 0.3f, 0.95f);
            continue;
         }
         if (packOptions.texelsPerUnit >= densityCeiling)
            break;
         const float scaleUp = static_cast<float>(options.maxDimension) * 0.85f / static_cast<float>(dim);
         if (scaleUp < 1.08f)
            break;
         const float increased = min(packOptions.texelsPerUnit * powf(scaleUp, 1.8f), densityCeiling);
         if (increased <= packOptions.texelsPerUnit * 1.05f)
            break;
         PLOGI << "Bake UV attempt " << (attempt + 1) << " produced a " << atlas->width << 'x' << atlas->height << " atlas (" << atlas->chartCount << " charts) with headroom in the "
               << options.maxDimension << " texel budget: increasing texel density from " << packOptions.texelsPerUnit << " to " << increased;
         packOptions.texelsPerUnit = increased;
      }
      if (cancel != nullptr && cancel->load(std::memory_order_acquire))
      {
         result.error = "bake UV generation cancelled";
         xatlas::Destroy(atlas);
         return result;
      }

      if (atlas->atlasCount != 1)
      {
         result.error = std::format("xatlas produced {} sub-atlases instead of one shared bake UV space", atlas->atlasCount);
         xatlas::Destroy(atlas);
         return result;
      }

      result.width = atlas->width;
      result.height = atlas->height;
      result.chartCount = atlas->chartCount;
      result.texelsPerUnit = atlas->texelsPerUnit;
      result.utilization = atlas->atlasCount > 0 && atlas->utilization != nullptr ? atlas->utilization[0] : 0.f;
      result.meshes.reserve(atlas->meshCount);

      uint32_t vertexOffset = 0;
      uint32_t indexOffset = 0;
      for (uint32_t meshIndex = 0; meshIndex < atlas->meshCount; meshIndex++)
      {
         const xatlas::Mesh &mesh = atlas->meshes[meshIndex];
         const ReceiverInput &input = inputs[meshIndex];
         BakeUvMesh outMesh;
         outMesh.name = input.name;
         outMesh.stableKey = input.stableKey;
         outMesh.firstVertex = vertexOffset;
         outMesh.vertexCount = mesh.vertexCount;
         outMesh.firstIndex = indexOffset;
         outMesh.indexCount = mesh.indexCount;
         outMesh.chartCount = mesh.chartCount;
         outMesh.spanIndices = input.spanIndices;
         result.meshes.push_back(std::move(outMesh));

         result.vertices.reserve(result.vertices.size() + mesh.vertexCount);
         uint32_t meshInvalidVertices = 0;
         for (uint32_t i = 0; i < mesh.vertexCount; i++)
         {
            const xatlas::Vertex &vertex = mesh.vertexArray[i];
            const Vertex3D_NoTex2 &source = input.compactVertices[vertex.xref];
            BakeUvVertex out;
            out.x = source.x;
            out.y = source.y;
            out.z = source.z;
            out.nx = source.nx;
            out.ny = source.ny;
            out.nz = source.nz;
            out.u = vertex.uv[0];
            out.v = vertex.uv[1];
            out.tu = source.tu;
            out.tv = source.tv;
            out.sourceVertex = input.compactToScene[vertex.xref];
            out.chartIndex = vertex.chartIndex;
            if (vertex.atlasIndex > 0)
            {
               result.error = std::format("xatlas vertex of '{}' was packed into a sub-atlas instead of the shared bake atlas", input.name);
               xatlas::Destroy(atlas);
               return result;
            }
            // xatlas excludes faces it considers invalid (degenerate indices, zero-length edges, zero-area
            // triangles, NaN positions/normals/UVs) from charting and emits their vertices outside any chart
            // with a zero UV. These faces rasterize nothing, so tolerating them only drops geometrically
            // invisible content from the bake instead of failing the whole atlas for one defective input mesh.
            if (vertex.atlasIndex < 0)
               meshInvalidVertices++;
            result.vertices.push_back(out);
         }
         if (meshInvalidVertices != 0)
         {
            result.invalidVertexCount += meshInvalidVertices;
            PLOGW << "Bake UV: " << meshInvalidVertices << " vertices of '" << input.name << "' belong to degenerate or invalid triangles excluded from the bake";
         }

         result.indices.reserve(result.indices.size() + mesh.indexCount);
         result.triMeshIndex.reserve(result.triMeshIndex.size() + mesh.indexCount / 3);
         result.triSourceTriangle.reserve(result.triSourceTriangle.size() + mesh.indexCount / 3);
         result.triScenePartIndex.reserve(result.triScenePartIndex.size() + mesh.indexCount / 3);
         for (uint32_t i = 0; i < mesh.indexCount; i++)
            result.indices.push_back(vertexOffset + mesh.indexArray[i]);
         for (uint32_t tri = 0; tri < mesh.indexCount / 3; tri++)
         {
            const uint32_t sceneTriangle = input.compactTriangles[tri];
            result.triMeshIndex.push_back(meshIndex);
            result.triSourceTriangle.push_back(sceneTriangle);
            result.triScenePartIndex.push_back(scene.triPartIndex[sceneTriangle]);
         }

         vertexOffset += mesh.vertexCount;
         indexOffset += mesh.indexCount;
      }
      result.success = result.width > 0 && result.height > 0 && !result.vertices.empty() && !result.indices.empty();
      if (!result.success)
         result.error = "xatlas produced an empty bake UV layout";
   }
   else
      result.error = addError;

   xatlas::Destroy(atlas);
   return result;
}
