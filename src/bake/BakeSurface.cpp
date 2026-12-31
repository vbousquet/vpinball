// license:GPLv3+

#include "core/stdafx.h"
#include "bake/BakeSurface.h"

namespace
{

inline double Edge(const double ax, const double ay, const double bx, const double by, const double cx, const double cy) { return (cx - ax) * (by - ay) - (cy - ay) * (bx - ax); }

inline uint32_t HashU32(uint32_t x)
{
   x ^= x >> 16;
   x *= 0x7feb352dU;
   x ^= x >> 15;
   x *= 0x846ca68bU;
   x ^= x >> 16;
   return x;
}

inline void BarycentricUV(
   const double ax, const double ay, const double bx, const double by, const double cx, const double cy, const double px, const double py, double &w0, double &w1, double &w2)
{
   const double area = Edge(ax, ay, bx, by, cx, cy);
   w0 = Edge(bx, by, cx, cy, px, py) / area;
   w1 = Edge(cx, cy, ax, ay, px, py) / area;
   w2 = Edge(ax, ay, bx, by, px, py) / area;
}

inline bool TriangleIntersectsTexel(const double ax, const double ay, const double bx, const double by, const double cx, const double cy, const int x, const int y)
{
   const double minU = min(ax, min(bx, cx));
   const double maxU = max(ax, max(bx, cx));
   const double minV = min(ay, min(by, cy));
   const double maxV = max(ay, max(by, cy));
   if (maxU < static_cast<double>(x) || minU > static_cast<double>(x + 1) || maxV < static_cast<double>(y) || minV > static_cast<double>(y + 1))
      return false;

   const double xs[3] = { ax, bx, cx };
   const double ys[3] = { ay, by, cy };
   const double centerX = static_cast<double>(x) + 0.5;
   const double centerY = static_cast<double>(y) + 0.5;
   for (int edge = 0; edge < 3; edge++)
   {
      const int next = edge == 2 ? 0 : edge + 1;
      const double axisX = -(ys[next] - ys[edge]);
      const double axisY = xs[next] - xs[edge];
      if (axisX == 0.0 && axisY == 0.0)
         continue;
      double minProjection = DBL_MAX;
      double maxProjection = -DBL_MAX;
      for (int corner = 0; corner < 3; corner++)
      {
         const double projection = xs[corner] * axisX + ys[corner] * axisY;
         minProjection = min(minProjection, projection);
         maxProjection = max(maxProjection, projection);
      }
      const double centerProjection = centerX * axisX + centerY * axisY;
      const double boxRadius = 0.5 * (fabs(axisX) + fabs(axisY));
      if (minProjection > centerProjection + boxRadius || maxProjection < centerProjection - boxRadius)
         return false;
   }
   return true;
}

inline double ClosestPointOnTriangleUV(
   const double ax, const double ay, const double bx, const double by, const double cx, const double cy, const double px, const double py, double &w0, double &w1, double &w2)
{
   const double xs[3] = { ax, bx, cx };
   const double ys[3] = { ay, by, cy };
   double bestDistance2 = DBL_MAX;
   double qx = ax;
   double qy = ay;
   for (int edge = 0; edge < 3; edge++)
   {
      const int next = edge == 2 ? 0 : edge + 1;
      const double ex = xs[next] - xs[edge];
      const double ey = ys[next] - ys[edge];
      const double length2 = ex * ex + ey * ey;
      const double t = length2 > 0.0 ? clamp(((px - xs[edge]) * ex + (py - ys[edge]) * ey) / length2, 0.0, 1.0) : 0.0;
      const double exx = xs[edge] + ex * t;
      const double eyy = ys[edge] + ey * t;
      const double dx = px - exx;
      const double dy = py - eyy;
      const double distance2 = dx * dx + dy * dy;
      if (distance2 < bestDistance2)
      {
         bestDistance2 = distance2;
         qx = exx;
         qy = eyy;
      }
   }
   BarycentricUV(ax, ay, bx, by, cx, cy, qx, qy, w0, w1, w2);
   return bestDistance2;
}

} // namespace

BakeReceiverSurface BakeSurface::RasterizeReceivers(const BakeUvLayout &uv)
{
   BakeReceiverSurface surface;
   surface.width = uv.width;
   surface.height = uv.height;
   const size_t pixelCount = static_cast<size_t>(uv.width) * uv.height;
   surface.coverage.assign(pixelCount, 0);
   surface.texels.resize(pixelCount);
   if (!uv.success || uv.width == 0 || uv.height == 0)
   {
      surface.error = "invalid bake UV layout";
      return surface;
   }

   vector<double> bestDistance(pixelCount, DBL_MAX);
   for (uint32_t tri = 0; tri < uv.indices.size() / 3; tri++)
   {
      const BakeUvVertex &a = uv.vertices[uv.indices[3 * tri + 0]];
      const BakeUvVertex &b = uv.vertices[uv.indices[3 * tri + 1]];
      const BakeUvVertex &c = uv.vertices[uv.indices[3 * tri + 2]];
      const double area = Edge(a.u, a.v, b.u, b.v, c.u, c.v);
      if (fabs(area) < 1e-12)
         continue;

      const double minU = min(static_cast<double>(a.u), min(static_cast<double>(b.u), static_cast<double>(c.u)));
      const double maxU = max(static_cast<double>(a.u), max(static_cast<double>(b.u), static_cast<double>(c.u)));
      const double minV = min(static_cast<double>(a.v), min(static_cast<double>(b.v), static_cast<double>(c.v)));
      const double maxV = max(static_cast<double>(a.v), max(static_cast<double>(b.v), static_cast<double>(c.v)));
      const int x0 = std::max(0, static_cast<int>(ceil(minU - 1.0)));
      const int x1 = std::min(static_cast<int>(uv.width) - 1, static_cast<int>(floor(maxU)));
      const int y0 = std::max(0, static_cast<int>(ceil(minV - 1.0)));
      const int y1 = std::min(static_cast<int>(uv.height) - 1, static_cast<int>(floor(maxV)));
      for (int y = y0; y <= y1; y++)
         for (int x = x0; x <= x1; x++)
         {
            const double px = x + 0.5;
            const double py = y + 0.5;
            double w0, w1, w2;
            BarycentricUV(a.u, a.v, b.u, b.v, c.u, c.v, px, py, w0, w1, w2);
            double distance2 = 0.0;
            if (w0 < -1e-7 || w1 < -1e-7 || w2 < -1e-7)
            {
               if (!TriangleIntersectsTexel(a.u, a.v, b.u, b.v, c.u, c.v, x, y))
                  continue;
               distance2 = ClosestPointOnTriangleUV(a.u, a.v, b.u, b.v, c.u, c.v, px, py, w0, w1, w2);
            }

            const double cw0 = max(0.0, w0);
            const double cw1 = max(0.0, w1);
            const double cw2 = max(0.0, w2);
            const double weightSum = cw0 + cw1 + cw2;
            if (weightSum <= 1e-12)
               continue;
            const size_t pixel = static_cast<size_t>(y) * uv.width + x;
            if (distance2 >= bestDistance[pixel])
               continue;
            bestDistance[pixel] = distance2;

            const float fw0 = static_cast<float>(cw0 / weightSum);
            const float fw1 = static_cast<float>(cw1 / weightSum);
            const float fw2 = static_cast<float>(cw2 / weightSum);
            BakeReceiverTexel &out = surface.texels[pixel];
            out.tu = fw0 * a.tu + fw1 * b.tu + fw2 * c.tu;
            out.tv = fw0 * a.tv + fw1 * b.tv + fw2 * c.tv;
            out.x = fw0 * a.x + fw1 * b.x + fw2 * c.x;
            out.y = fw0 * a.y + fw1 * b.y + fw2 * c.y;
            out.z = fw0 * a.z + fw1 * b.z + fw2 * c.z;
            float nx = fw0 * a.nx + fw1 * b.nx + fw2 * c.nx;
            float ny = fw0 * a.ny + fw1 * b.ny + fw2 * c.ny;
            float nz = fw0 * a.nz + fw1 * b.nz + fw2 * c.nz;
            const float nl = sqrtf(nx * nx + ny * ny + nz * nz);
            if (nl > 1e-8f)
            {
               nx /= nl;
               ny /= nl;
               nz /= nl;
            }
            else
            {
               const float e1x = b.x - a.x, e1y = b.y - a.y, e1z = b.z - a.z;
               const float e2x = c.x - a.x, e2y = c.y - a.y, e2z = c.z - a.z;
               nx = e1y * e2z - e1z * e2y;
               ny = e1z * e2x - e1x * e2z;
               nz = e1x * e2y - e1y * e2x;
               const float fl = sqrtf(nx * nx + ny * ny + nz * nz) + 1e-12f;
               nx /= fl;
               ny /= fl;
               nz /= fl;
            }
            out.nx = nx;
            out.ny = ny;
            out.nz = nz;
            out.partIndex = uv.triScenePartIndex[tri];
            out.chartIndex = a.chartIndex;
            surface.coverage[pixel] = 1;
         }
   }
   surface.success = true;
   return surface;
}

vector<uint8_t> BakeSurface::DenoiseBakeData(const vector<uint8_t> &data, const BakeReceiverSurface &surface, const int radius)
{
   const size_t pixelCount = static_cast<size_t>(surface.width) * surface.height;
   if (!surface.success || data.size() != pixelCount * 4 || surface.coverage.size() != pixelCount || surface.texels.size() != pixelCount)
      return data;

   vector<uint8_t> out = data;
   for (uint32_t y = 0; y < surface.height; y++)
      for (uint32_t x = 0; x < surface.width; x++)
      {
         const size_t pixel = static_cast<size_t>(y) * surface.width + x;
         if (surface.coverage[pixel] == 0)
            continue;
         const BakeReceiverTexel &center = surface.texels[pixel];
         double weightedAO = 0.0;
         double weightedNX = 0.0;
         double weightedNY = 0.0;
         double weightedNZ = 0.0;
         double weightSum = 0.0;
         for (int dy = -radius; dy <= radius; dy++)
            for (int dx = -radius; dx <= radius; dx++)
            {
               const int nx = static_cast<int>(x) + dx;
               const int ny = static_cast<int>(y) + dy;
               if (nx < 0 || ny < 0 || nx >= static_cast<int>(surface.width) || ny >= static_cast<int>(surface.height))
                  continue;
               const size_t np = static_cast<size_t>(ny) * surface.width + nx;
               if (surface.coverage[np] == 0)
                  continue;
               const BakeReceiverTexel &neighbor = surface.texels[np];
               const float normalDot = center.nx * neighbor.nx + center.ny * neighbor.ny + center.nz * neighbor.nz;
               if (normalDot < 0.35f)
                  continue;
               const float px = center.x - neighbor.x;
               const float py = center.y - neighbor.y;
               const float pz = center.z - neighbor.z;
               const float positionDistance2 = px * px + py * py + pz * pz;
               const float texelDistance2 = static_cast<float>(dx * dx + dy * dy);
               const double spatialWeight = exp(-static_cast<double>(texelDistance2) * 0.35);
               const double positionWeight = exp(-static_cast<double>(positionDistance2) / (2.0 * 8.0 * 8.0));
               const double normalWeight = pow(static_cast<double>(normalDot), 8.0);
               const double chartWeight = center.chartIndex == neighbor.chartIndex ? 1.0 : 0.1;
               const double weight = spatialWeight * positionWeight * normalWeight * chartWeight;
               const uint8_t *sample = &data[np * 4];
               weightedNX += weight * (static_cast<double>(sample[0]) * (2.0 / 255.0) - 1.0);
               weightedNY += weight * (static_cast<double>(sample[1]) * (2.0 / 255.0) - 1.0);
               weightedNZ += weight * (static_cast<double>(sample[2]) * (2.0 / 255.0) - 1.0);
               weightedAO += weight * static_cast<double>(sample[3]) * (1.0 / 255.0);
               weightSum += weight;
            }
         if (weightSum > 1e-8)
            EncodeBakeDataRGBA(&out[pixel * 4], static_cast<float>(weightedAO / weightSum), static_cast<float>(weightedNX), static_cast<float>(weightedNY), static_cast<float>(weightedNZ),
               center.nx, center.ny, center.nz);
      }
   return out;
}

void BakeSurface::DilateRGBA(vector<uint8_t> &values, vector<uint8_t> valid, const uint32_t width, const uint32_t height, const uint32_t texels)
{
   static constexpr int dx[8] = { -1, 0, 1, -1, 1, -1, 0, 1 };
   static constexpr int dy[8] = { -1, -1, -1, 0, 0, 1, 1, 1 };
   for (uint32_t iteration = 0; iteration < texels; iteration++)
   {
      const vector<uint8_t> srcValues = values;
      const vector<uint8_t> srcValid = valid;
      for (uint32_t y = 0; y < height; y++)
         for (uint32_t x = 0; x < width; x++)
         {
            const size_t o = static_cast<size_t>(y) * width + x;
            if (srcValid[o] != 0)
               continue;
            for (int n = 0; n < 8; n++)
            {
               const int nx = static_cast<int>(x) + dx[n];
               const int ny = static_cast<int>(y) + dy[n];
               if (nx < 0 || ny < 0 || nx >= static_cast<int>(width) || ny >= static_cast<int>(height))
                  continue;
               const size_t no = static_cast<size_t>(ny) * width + nx;
               if (srcValid[no] != 0)
               {
                  memcpy(&values[o * 4], &srcValues[no * 4], 4);
                  valid[o] = 1;
                  break;
               }
            }
         }
   }
}

vector<uint8_t> BakeSurface::CreateUvDiagnosticRGB(const BakeUvLayout &uv, const BakeReceiverSurface &surface)
{
   const size_t pixelCount = static_cast<size_t>(surface.width) * surface.height;
   vector<uint8_t> rgb(pixelCount * 3, 0);
   if (!surface.success || surface.width == 0 || surface.height == 0)
      return rgb;
   for (uint32_t y = 0; y < surface.height; y++)
      for (uint32_t x = 0; x < surface.width; x++)
      {
         const size_t pixel = static_cast<size_t>(y) * surface.width + x;
         if (surface.coverage[pixel] == 0)
            continue;
         const int32_t chart = surface.texels[pixel].chartIndex;
         const uint32_t h = HashU32(static_cast<uint32_t>(chart >= 0 ? chart : 0x7fffffffU));
         rgb[pixel * 3 + 0] = static_cast<uint8_t>(64 + (h & 0xbfU));
         rgb[pixel * 3 + 1] = static_cast<uint8_t>(64 + ((h >> 8) & 0xbfU));
         rgb[pixel * 3 + 2] = static_cast<uint8_t>(64 + ((h >> 16) & 0xbfU));
      }
   return rgb;
}
