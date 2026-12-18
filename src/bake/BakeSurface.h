// license:GPLv3+

#pragma once

#include "bake/BakeUV.h"

struct BakeReceiverTexel
{
   float x = 0.f, y = 0.f, z = 0.f;
   float nx = 0.f, ny = 0.f, nz = 1.f;
   uint32_t partIndex = 0;
   int32_t chartIndex = -1;
};

struct BakeReceiverSurface
{
   bool success = false;
   string error;
   uint32_t width = 0;
   uint32_t height = 0;
   vector<uint8_t> coverage; // 1 at texel centers covered by receiver triangles
   vector<BakeReceiverTexel> texels;
};

namespace BakeSurface
{

// Rasterize receiver triangles at texel centers, interpolating rest-pose positions/normals.
BakeReceiverSurface RasterizeReceivers(const BakeUvLayout &uv);

// Geometry/chart-aware edge-preserving spatial filter for covered texels. Input and output are
// dense R8 visibility images sized width*height. Invalid texels are copied through unchanged.
vector<uint8_t> DenoiseAO(const vector<uint8_t> &ao, const BakeReceiverSurface &surface, int radius = 2);

// Binary dilation of valid receiver values into padding texels, for robust bilinear filtering.
void DilateR8(vector<uint8_t> &values, vector<uint8_t> valid, uint32_t width, uint32_t height, uint32_t texels);

// RGB visualization of bake UV coordinates/chart ids, black outside receiver coverage.
vector<uint8_t> CreateUvDiagnosticRGB(const BakeUvLayout &uv, const BakeReceiverSurface &surface);

} // namespace BakeSurface
