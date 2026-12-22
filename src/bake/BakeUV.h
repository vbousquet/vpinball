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
   bool blockAlign = true;
};

struct BakeUvVertex
{
   float x = 0.f, y = 0.f, z = 0.f;
   float nx = 0.f, ny = 0.f, nz = 1.f;
   float u = 0.f, v = 0.f; // bake UV in pixel units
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

   vector<BakeUvVertex> vertices;
   vector<uint32_t> indices;
   vector<uint32_t> triMeshIndex; // per output triangle, index into meshes
   vector<uint32_t> triSourceTriangle; // per output triangle, index into BakeScene triangle array
   vector<uint32_t> triScenePartIndex; // per output triangle, index into BakeScene::parts
   vector<BakeUvMesh> meshes;
};

namespace BakeUV
{

BakeUvLayout Generate(const BakeScene &scene, const BakeUvOptions &options = BakeUvOptions());

} // namespace BakeUV
