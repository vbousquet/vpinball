// license:GPLv3+

#pragma once

#include "bake/BakeBvh.h"
#include "bake/BakeScene.h"
#include "bake/BakeSurface.h"

// CPU-side packing of the bake scene into the flat GPU compute layout consumed by
// cs_bake_ao.sc and cs_bake_direct.sc. All arrays are vec4 elements (4 floats) with manual
// indexing, kept free of structs so the same layout serves typed-buffer backends (dxbc)
// and structured buffer backends alike. Pure data transformation, unit-testable without a GPU.
struct BakeGpuSceneData
{
   // 2 entries per atlas texel: (x, y, z, validFlag), (nx, ny, nz, receiver part index)
   vector<float> texels;
   // 2 entries per scene vertex: (x, y, z, tu), (nx, ny, nz, tv)
   vector<float> vertices;
   // 1 entry per triangle: (ia, ib, ic, partIndex) as uint bits in float storage
   vector<float> triangles;
   // BVH triangle reordering, 4 uints (bit-cast) packed per vec4 entry
   vector<float> triIndices;
   // 2 entries per BVH node, see BakeBvh::ExportGpuData
   vector<float> nodes;
   // 2 entries per part span:
   // - (effectiveOpacity, alphaTestValue, baseTextureRectIndex, occluderFlag)
   // - (materialIndex, ormTextureRectIndex, unused, unused)
   vector<float> parts;
   // 1 entry per material: (thinSurfaceTransmission, linearBaseR, linearBaseG, linearBaseB)
   vector<float> materials;
   // 2 entries per light: (posX, posY, posZ, emitterRadius), (intensityTimesColorLuminance, falloff, unused, unused)
   vector<float> lights;
   // 1 entry per texture rect: (x0, y0, width, height) in texture atlas texels
   vector<float> textureRects;
   // RGBA8 texture atlas, shelf-packed texture rects. RGB is canonicalized to linear bytes;
   // alpha remains a linear coverage/transmission-mask coefficient.
   vector<uint8_t> textureAtlas;
   uint32_t textureAtlasWidth = 0;
   uint32_t textureAtlasHeight = 0;
   uint32_t texelCount = 0;
   uint32_t triangleCount = 0;
   uint32_t lightCount = 0;
   bool success = false;
   string error;
};

namespace BakeGpuScene
{

// Packs the scene, receiver surface and BVH into the GPU compute layout. Occluder textures
// are extracted into a single atlas (downscaled to a budget). Textures are dropped when they
// cannot affect coverage or spectral transmission, matching the CPU kernel's no-op behavior.
BakeGpuSceneData Pack(const BakeScene &scene, const BakeReceiverSurface &surface, const BakeBvh &bvh);

} // namespace BakeGpuScene
