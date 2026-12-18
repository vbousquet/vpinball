// license:GPLv3+

#include "core/stdafx.h"
#include "BakeBvh.h"

namespace
{

constexpr uint32_t kLeafSize = 4;
constexpr uint32_t kBinCount = 12;
constexpr uint32_t kMaxDepth = 64;

// Slab test of a ray against a node box, using precomputed inverse direction.
// Returns the near/far t range overlap of [minT, maxT], or false when missed.
inline bool RayBox(const float boundsMin[3], const float boundsMax[3], const float ro[3], const float invDir[3], float &nearT, float &farT)
{
   float t0 = (boundsMin[0] - ro[0]) * invDir[0];
   float t1 = (boundsMax[0] - ro[0]) * invDir[0];
   nearT = min(t0, t1);
   farT = max(t0, t1);
   for (int axis = 1; axis < 3; axis++)
   {
      t0 = (boundsMin[axis] - ro[axis]) * invDir[axis];
      t1 = (boundsMax[axis] - ro[axis]) * invDir[axis];
      nearT = max(nearT, min(t0, t1));
      farT = min(farT, max(t0, t1));
   }
   return farT >= nearT;
}

} // namespace

BakeBvh::BakeBvh(const vector<Vertex3D_NoTex2> &vertices, const vector<uint32_t> &indices)
   : m_vertices(vertices)
   , m_indices(indices)
{
   const size_t triCount = indices.size() / 3;
   vector<Vertex3Ds> centroids(triCount);
   vector<uint32_t> triOrder(triCount);
   for (size_t i = 0; i < triCount; i++)
   {
      const Vertex3D_NoTex2 &a = vertices[indices[3 * i]];
      const Vertex3D_NoTex2 &b = vertices[indices[3 * i + 1]];
      const Vertex3D_NoTex2 &c = vertices[indices[3 * i + 2]];
      centroids[i] = Vertex3Ds((a.x + b.x + c.x) / 3.f, (a.y + b.y + c.y) / 3.f, (a.z + b.z + c.z) / 3.f);
      triOrder[i] = (uint32_t)i;
   }
   m_triIndices = triOrder;
   if (triCount > 0)
      BuildNode(0, (uint32_t)triCount, centroids, triOrder, 0);
}

uint32_t BakeBvh::BuildNode(uint32_t start, uint32_t count, vector<Vertex3Ds> &centroids, vector<uint32_t> &triOrder, uint32_t depth)
{
   // triOrder[start..start+count) is this node's working range; m_triIndices mirrors it
   const uint32_t nodeIndex = (uint32_t)m_nodes.size();
   m_nodes.push_back(Node());
   Node &node = m_nodes.back();

   // Node bounds over the triangles' vertices
   float bmin[3] = { FLT_MAX, FLT_MAX, FLT_MAX };
   float bmax[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
   float cmin[3] = { FLT_MAX, FLT_MAX, FLT_MAX };
   float cmax[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
   for (uint32_t i = start; i < start + count; i++)
   {
      const uint32_t tri = triOrder[i];
      for (int k = 0; k < 3; k++)
      {
         const Vertex3D_NoTex2 &v = m_vertices[m_indices[3 * tri + k]];
         bmin[0] = min(bmin[0], v.x);
         bmin[1] = min(bmin[1], v.y);
         bmin[2] = min(bmin[2], v.z);
         bmax[0] = max(bmax[0], v.x);
         bmax[1] = max(bmax[1], v.y);
         bmax[2] = max(bmax[2], v.z);
      }
      const Vertex3Ds &c = centroids[tri];
      cmin[0] = min(cmin[0], c.x);
      cmin[1] = min(cmin[1], c.y);
      cmin[2] = min(cmin[2], c.z);
      cmax[0] = max(cmax[0], c.x);
      cmax[1] = max(cmax[1], c.y);
      cmax[2] = max(cmax[2], c.z);
   }
   memcpy(node.boundsMin, bmin, sizeof(bmin));
   memcpy(node.boundsMax, bmax, sizeof(bmax));

   if (count <= kLeafSize || depth >= kMaxDepth)
   {
      node.triStart = start;
      node.triCount = count;
      // commit the spatially reordered triangle order for this leaf
      for (uint32_t i = start; i < start + count; i++)
         m_triIndices[i] = triOrder[i];
      return nodeIndex;
   }

   // SAH-binned split along the longest centroid axis
   int axis = 0;
   if (cmax[1] - cmin[1] > cmax[0] - cmin[0])
      axis = 1;
   if (cmax[2] - cmin[2] > cmax[axis] - cmin[axis])
      axis = 2;
   const float extent = cmax[axis] - cmin[axis];
   if (extent < 1e-9f)
   {
      // coincident centroids: no spatial split possible
      node.triStart = start;
      node.triCount = count;
      for (uint32_t i = start; i < start + count; i++)
         m_triIndices[i] = triOrder[i];
      return nodeIndex;
   }

   struct Bin
   {
      uint32_t count = 0;
      float bmin[3] = { FLT_MAX, FLT_MAX, FLT_MAX };
      float bmax[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
   };
   Bin bins[kBinCount];
   const float invExtent = (float)kBinCount / extent;
   for (uint32_t i = start; i < start + count; i++)
   {
      const uint32_t tri = triOrder[i];
      const float c = axis == 0 ? centroids[tri].x : axis == 1 ? centroids[tri].y : centroids[tri].z;
      const int bin = min((int)((c - cmin[axis]) * invExtent), (int)kBinCount - 1);
      Bin &b = bins[bin];
      b.count++;
      for (int k = 0; k < 3; k++)
      {
         const Vertex3D_NoTex2 &v = m_vertices[m_indices[3 * tri + k]];
         const float vc[3] = { v.x, v.y, v.z };
         b.bmin[k] = min(b.bmin[k], vc[k]);
         b.bmax[k] = max(b.bmax[k], vc[k]);
      }
   }

   // Evaluate the SAH cost of each split plane
   const auto areaOf = [](const float mn[3], const float mx[3])
   {
      const float dx = mx[0] - mn[0], dy = mx[1] - mn[1], dz = mx[2] - mn[2];
      return dx * dy + dy * dz + dz * dx; // half area, comparison-stable
   };
   float bestCost = FLT_MAX;
   int bestSplit = -1;
   for (int s = 1; s < (int)kBinCount; s++)
   {
      uint32_t leftCount = 0, rightCount = 0;
      float lmin[3] = { FLT_MAX, FLT_MAX, FLT_MAX }, lmax[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
      float rmin[3] = { FLT_MAX, FLT_MAX, FLT_MAX }, rmax[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
      for (int i = 0; i < s; i++)
      {
         leftCount += bins[i].count;
         for (int k = 0; k < 3; k++)
         {
            lmin[k] = min(lmin[k], bins[i].bmin[k]);
            lmax[k] = max(lmax[k], bins[i].bmax[k]);
         }
      }
      for (int i = s; i < (int)kBinCount; i++)
      {
         rightCount += bins[i].count;
         for (int k = 0; k < 3; k++)
         {
            rmin[k] = min(rmin[k], bins[i].bmin[k]);
            rmax[k] = max(rmax[k], bins[i].bmax[k]);
         }
      }
      if (leftCount == 0 || rightCount == 0)
         continue;
      const float cost = areaOf(lmin, lmax) * (float)leftCount + areaOf(rmin, rmax) * (float)rightCount;
      if (cost < bestCost)
      {
         bestCost = cost;
         bestSplit = s;
      }
   }
   if (bestSplit == -1)
   {
      node.triStart = start;
      node.triCount = count;
      for (uint32_t i = start; i < start + count; i++)
         m_triIndices[i] = triOrder[i];
      return nodeIndex;
   }

   // Partition the range around the split plane: [start, i) left, [right, end) right
   uint32_t i = start;
   uint32_t right = start + count;
   while (i < right)
   {
      const uint32_t tri = triOrder[i];
      const float c = axis == 0 ? centroids[tri].x : axis == 1 ? centroids[tri].y : centroids[tri].z;
      const int bin = min((int)((c - cmin[axis]) * invExtent), (int)kBinCount - 1);
      if (bin < bestSplit)
         i++;
      else
      {
         right--;
         std::swap(triOrder[i], triOrder[right]);
      }
   }
   const uint32_t leftCount = i - start;
   if (leftCount == 0 || leftCount == count)
   {
      node.triStart = start;
      node.triCount = count;
      for (uint32_t i = start; i < start + count; i++)
         m_triIndices[i] = triOrder[i];
      return nodeIndex;
   }

   // Depth-first layout: the left subtree immediately follows this node; the right subtree index
   // depends on the left subtree size, so both child indices are stored
   const uint32_t leftIndex = BuildNode(start, leftCount, centroids, triOrder, depth + 1);
   const uint32_t rightIndex = BuildNode(start + leftCount, count - leftCount, centroids, triOrder, depth + 1);
   assert(rightIndex > leftIndex);
   m_nodes[nodeIndex].childLeft = leftIndex;
   m_nodes[nodeIndex].childRight = rightIndex;
   m_nodes[nodeIndex].triCount = 0;
   return nodeIndex;
}

void BakeBvh::ExportGpuData(vector<float> &nodeData, vector<uint32_t> &triIndices) const
{
   nodeData.clear();
   nodeData.reserve(m_nodes.size() * 8);
   const auto uintAsFloat = [](const uint32_t v)
   {
      float f;
      memcpy(&f, &v, sizeof(f));
      return f;
   };
   for (const Node &node : m_nodes)
   {
      const bool leaf = node.triCount != 0;
      nodeData.push_back(node.boundsMin[0]);
      nodeData.push_back(node.boundsMin[1]);
      nodeData.push_back(node.boundsMin[2]);
      nodeData.push_back(uintAsFloat(leaf ? node.triStart : node.childLeft));
      nodeData.push_back(node.boundsMax[0]);
      nodeData.push_back(node.boundsMax[1]);
      nodeData.push_back(node.boundsMax[2]);
      nodeData.push_back(uintAsFloat(leaf ? (0x80000000u | node.triCount) : node.childRight));
   }
   triIndices = m_triIndices;
}

bool BakeBvh::IntersectTri(const uint32_t tri, const Vertex3Ds &ro, const Vertex3Ds &rd, const float maxDist, Hit &hit) const
{
   // Moeller-Trumbore, double-sided
   const Vertex3D_NoTex2 &a = m_vertices[m_indices[3 * tri]];
   const Vertex3D_NoTex2 &b = m_vertices[m_indices[3 * tri + 1]];
   const Vertex3D_NoTex2 &c = m_vertices[m_indices[3 * tri + 2]];
   const float e1x = b.x - a.x, e1y = b.y - a.y, e1z = b.z - a.z;
   const float e2x = c.x - a.x, e2y = c.y - a.y, e2z = c.z - a.z;
   const float px = rd.y * e2z - rd.z * e2y;
   const float py = rd.z * e2x - rd.x * e2z;
   const float pz = rd.x * e2y - rd.y * e2x;
   const float det = e1x * px + e1y * py + e1z * pz;
   if (fabsf(det) < 1e-12f)
      return false; // ray parallel to the triangle plane
   const float invDet = 1.f / det;
   const float tx = ro.x - a.x, ty = ro.y - a.y, tz = ro.z - a.z;
   const float u = (tx * px + ty * py + tz * pz) * invDet;
   if (u < 0.f || u > 1.f)
      return false;
   const float qx = ty * e1z - tz * e1y;
   const float qy = tz * e1x - tx * e1z;
   const float qz = tx * e1y - ty * e1x;
   const float v = (rd.x * qx + rd.y * qy + rd.z * qz) * invDet;
   if (v < 0.f || u + v > 1.f)
      return false;
   const float t = (e2x * qx + e2y * qy + e2z * qz) * invDet;
   if (t < 0.f || t >= maxDist || t >= hit.dist)
      return false;
   hit.dist = t;
   hit.u = u;
   hit.v = v;
   hit.tri = tri;
   return true;
}

bool BakeBvh::Intersect(const Vertex3Ds &ro, const Vertex3Ds &rd, const float maxDist, Hit &hit, const vector<uint8_t> *skip) const
{
   if (m_nodes.empty())
      return false;
   const float roArr[3] = { ro.x, ro.y, ro.z };
   const float invDir[3] = { rd.x != 0.f ? 1.f / rd.x : FLT_MAX, rd.y != 0.f ? 1.f / rd.y : FLT_MAX, rd.z != 0.f ? 1.f / rd.z : FLT_MAX };

   hit.dist = maxDist;
   bool found = false;

   // Ordered traversal: descend near child first for early closest-hit pruning
   uint32_t stack[128];
   float stackT[128];
   int stackSize = 0;
   float nearT, farT;
   if (!RayBox(m_nodes[0].boundsMin, m_nodes[0].boundsMax, roArr, invDir, nearT, farT) || nearT >= hit.dist || farT < 0.f)
      return false;
   stack[stackSize] = 0;
   stackT[stackSize] = nearT;
   stackSize++;

   while (stackSize > 0)
   {
      stackSize--;
      const uint32_t nodeIndex = stack[stackSize];
      const float nodeT = stackT[stackSize];
      if (nodeT >= hit.dist)
         continue; // the whole subtree is farther than the closest hit
      const Node &node = m_nodes[nodeIndex];
      if (node.triCount != 0)
      {
         for (uint32_t i = 0; i < node.triCount; i++)
         {
            const uint32_t tri = m_triIndices[node.triStart + i];
            if (skip != nullptr && tri < skip->size() && (*skip)[tri] != 0)
               continue; // fully transmitting surface (bake transmission approximation)
            if (IntersectTri(tri, ro, rd, hit.dist, hit))
               found = true;
         }
         continue;
      }
      const uint32_t left = node.childLeft;
      const uint32_t right = node.childRight;
      float leftNear, leftFar, rightNear, rightFar;
      const bool hitLeft = RayBox(m_nodes[left].boundsMin, m_nodes[left].boundsMax, roArr, invDir, leftNear, leftFar) && leftNear < hit.dist && leftFar >= 0.f;
      const bool hitRight = RayBox(m_nodes[right].boundsMin, m_nodes[right].boundsMax, roArr, invDir, rightNear, rightFar) && rightNear < hit.dist && rightFar >= 0.f;
      if (hitLeft && hitRight)
      {
         // push far child first so the near child pops first
         if (leftNear < rightNear)
         {
            stack[stackSize] = right;
            stackT[stackSize] = rightNear;
            stackSize++;
            stack[stackSize] = left;
            stackT[stackSize] = leftNear;
            stackSize++;
         }
         else
         {
            stack[stackSize] = left;
            stackT[stackSize] = leftNear;
            stackSize++;
            stack[stackSize] = right;
            stackT[stackSize] = rightNear;
            stackSize++;
         }
      }
      else if (hitLeft)
      {
         stack[stackSize] = left;
         stackT[stackSize] = leftNear;
         stackSize++;
      }
      else if (hitRight)
      {
         stack[stackSize] = right;
         stackT[stackSize] = rightNear;
         stackSize++;
      }
   }
   return found;
}

bool BakeBvh::Occluded(const Vertex3Ds &ro, const Vertex3Ds &rd, const float maxDist, const vector<uint8_t> *skip) const
{
   if (m_nodes.empty())
      return false;
   const float roArr[3] = { ro.x, ro.y, ro.z };
   const float invDir[3] = { rd.x != 0.f ? 1.f / rd.x : FLT_MAX, rd.y != 0.f ? 1.f / rd.y : FLT_MAX, rd.z != 0.f ? 1.f / rd.z : FLT_MAX };

   uint32_t stack[128];
   int stackSize = 0;
   float nearT, farT;
   if (!RayBox(m_nodes[0].boundsMin, m_nodes[0].boundsMax, roArr, invDir, nearT, farT) || nearT >= maxDist || farT < 0.f)
      return false;
   stack[stackSize++] = 0;

   Hit hit;
   while (stackSize > 0)
   {
      const uint32_t nodeIndex = stack[--stackSize];
      const Node &node = m_nodes[nodeIndex];
      if (node.triCount != 0)
      {
         for (uint32_t i = 0; i < node.triCount; i++)
         {
            const uint32_t tri = m_triIndices[node.triStart + i];
            if (skip != nullptr && tri < skip->size() && (*skip)[tri] != 0)
               continue; // fully transmitting surface (bake transmission approximation)
            hit.dist = maxDist;
            if (IntersectTri(tri, ro, rd, maxDist, hit))
               return true;
         }
         continue;
      }
      const uint32_t left = node.childLeft;
      const uint32_t right = node.childRight;
      float leftNear, leftFar, rightNear, rightFar;
      if (RayBox(m_nodes[left].boundsMin, m_nodes[left].boundsMax, roArr, invDir, leftNear, leftFar) && leftNear < maxDist && leftFar >= 0.f)
         stack[stackSize++] = left;
      if (RayBox(m_nodes[right].boundsMin, m_nodes[right].boundsMax, roArr, invDir, rightNear, rightFar) && rightNear < maxDist && rightFar >= 0.f)
         stack[stackSize++] = right;
   }
   return false;
}
