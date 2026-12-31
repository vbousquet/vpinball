// license:GPLv3+

#pragma once

#include "bake/BakeUV.h"

struct BakeReceiverTexel
{
   float x = 0.f, y = 0.f, z = 0.f;
   float nx = 0.f, ny = 0.f, nz = 1.f;
   float tu = 0.f, tv = 0.f; // mesh texture UV at the texel (receiver sheet transmission)
   uint32_t partIndex = 0;
   int32_t chartIndex = -1;
};

struct BakeReceiverSurface
{
   bool success = false;
   string error;
   uint32_t width = 0;
   uint32_t height = 0;
   vector<uint8_t> coverage; // 1 at texels covered by receiver triangles (conservative rasterization)
   vector<BakeReceiverTexel> texels;
};

namespace BakeSurface
{

inline void EncodeBakeDataRGBA(uint8_t *dst, const float visibility, float bx, float by, float bz, const float fallbackNX, const float fallbackNY, const float fallbackNZ)
{
   float len2 = bx * bx + by * by + bz * bz;
   if (len2 < 1e-12f)
   {
      bx = fallbackNX;
      by = fallbackNY;
      bz = fallbackNZ;
      len2 = bx * bx + by * by + bz * bz;
   }
   const float invLen = 1.f / sqrtf(max(len2, 1e-12f));
   bx *= invLen;
   by *= invLen;
   bz *= invLen;
   dst[0] = static_cast<uint8_t>(clamp(static_cast<int>(lroundf((bx * 0.5f + 0.5f) * 255.f)), 0, 255));
   dst[1] = static_cast<uint8_t>(clamp(static_cast<int>(lroundf((by * 0.5f + 0.5f) * 255.f)), 0, 255));
   dst[2] = static_cast<uint8_t>(clamp(static_cast<int>(lroundf((bz * 0.5f + 0.5f) * 255.f)), 0, 255));
   dst[3] = static_cast<uint8_t>(clamp(static_cast<int>(lroundf(clamp(visibility, 0.f, 1.f) * 255.f)), 0, 255));
}

// Conservatively rasterize receiver triangles, interpolating rest-pose positions/normals.
BakeReceiverSurface RasterizeReceivers(const BakeUvLayout &uv);

// Geometry/chart-aware edge-preserving spatial filter for dense RGBA8 bake data (encoded bent
// normal in RGB, visibility in A). Invalid texels are copied through unchanged.
vector<uint8_t> DenoiseBakeData(const vector<uint8_t> &data, const BakeReceiverSurface &surface, int radius = 2);

// Binary dilation of valid receiver values into padding texels, for robust bilinear filtering.
void DilateRGBA(vector<uint8_t> &values, vector<uint8_t> valid, uint32_t width, uint32_t height, uint32_t texels);

// RGB visualization of bake UV coordinates/chart ids, black outside receiver coverage.
vector<uint8_t> CreateUvDiagnosticRGB(const BakeUvLayout &uv, const BakeReceiverSurface &surface);

} // namespace BakeSurface
