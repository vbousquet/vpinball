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

   vector<Vertex3D_NoTex2> compactVertices;
   vector<uint32_t> compactIndices;
   vector<uint32_t> compactToScene;
   vector<uint32_t> compactTriangles;
};

} // namespace

BakeUvLayout BakeUV::Generate(const BakeScene &scene, const BakeUvOptions &options)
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

   xatlas::Atlas *atlas = xatlas::Create();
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

      xatlas::MeshDecl decl;
      decl.vertexCount = static_cast<uint32_t>(input.compactVertices.size());
      decl.vertexPositionData = input.compactVertices.data();
      decl.vertexPositionStride = sizeof(Vertex3D_NoTex2);
      decl.vertexNormalData = reinterpret_cast<const uint8_t *>(input.compactVertices.data()) + 3 * sizeof(float);
      decl.vertexNormalStride = sizeof(Vertex3D_NoTex2);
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
      xatlas::PackOptions packOptions;
      packOptions.texelsPerUnit = options.texelsPerUnit;
      packOptions.padding = options.padding;
      packOptions.bilinear = true;
      packOptions.blockAlign = options.blockAlign;
      packOptions.bruteForce = false;
      xatlas::Generate(atlas, chartOptions, packOptions);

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
            out.sourceVertex = input.compactToScene[vertex.xref];
            out.chartIndex = vertex.chartIndex;
            if (vertex.atlasIndex != 0)
            {
               result.error = std::format("xatlas vertex of '{}' is outside the shared bake atlas", input.name);
               xatlas::Destroy(atlas);
               return result;
            }
            result.vertices.push_back(out);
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
