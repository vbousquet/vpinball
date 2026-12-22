// license:GPLv3+

#pragma once

#include "bake/BakeBvh.h"
#include "bake/BakeScene.h"
#include "bake/BakeSurface.h"

// CPU-side packing of the bake scene into the flat GPU compute layout consumed by
// cs_bake_ao.sc. All arrays are vec4 elements (4 floats) with manual indexing, kept
// free of structs so the same layout serves typed-buffer backends (dxbc) and structured
// buffer backends alike. Pure data transformation, unit-testable without a GPU.
struct BakeGpuSceneData
{
   // 2 entries per atlas texel: (x, y, z, validFlag), (nx, ny, nz, unused)
   vector<float> texels;
   // 2 entries per scene vertex: (x, y, z, tu), (nx, ny, nz, tv)
   vector<float> vertices;
   // 1 entry per triangle: (ia, ib, ic, partIndex) as uint bits in float storage
   vector<float> triangles;
   // BVH triangle reordering, 4 uints (bit-cast) packed per vec4 entry
   vector<float> triIndices;
   // 2 entries per BVH node, see BakeBvh::ExportGpuData
   vector<float> nodes;
   // 1 entry per part span: (effectiveOpacity, alphaTestValue, alphaRectIndex, occluderFlag)
   vector<float> parts;
   // 1 entry per alpha rect: (x0, y0, width, height) in alpha atlas texels
   vector<float> alphaRects;
   // RGBA8 alpha atlas (alpha replicated in all channels), shelf-packed texture rects
   vector<uint8_t> alphaAtlas;
   uint32_t alphaAtlasWidth = 0;
   uint32_t alphaAtlasHeight = 0;
   uint32_t texelCount = 0;
   uint32_t triangleCount = 0;
   bool success = false;
   string error;
};

namespace BakeGpuScene
{

// Packs the scene, receiver surface and BVH into the GPU compute layout. Occluder texture
// alpha is extracted into a single atlas (downscaled to a budget, textures without meaningful
// alpha are dropped, matching the CPU kernel's fully-opaque behavior for them).
BakeGpuSceneData Pack(const BakeScene &scene, const BakeReceiverSurface &surface, const BakeBvh &bvh);

} // namespace BakeGpuScene
