// license:GPLv3+

#pragma once

// CPU triangle BVH over the bake scene triangles, used by the progressive baker for
// light transport ray queries. Custom in-tree implementation (no dependency): SAH-binned
// recursive build in depth-first layout, ordered traversal for closest-hit, early-out
// any-hit traversal for shadow rays (which dominate the bake cost).
//
// Distinct from the physics kdtree: this indexes the visual triangles of the bake scene,
// double-sided (shadow rays must hit both windings), and reports barycentric coordinates
// for shading interpolation.
//
// Ray distances are expressed as the t parameter of ro + rd * t: the ray direction does
// not need to be normalized, t scales with it. Rays parallel to a triangle plane never
// hit it (grazing rays are the caller's concern, see the baker's ray offsetting).
class BakeBvh final
{
public:
   struct Hit
   {
      float dist = 0.f; // t parameter of the closest hit
      float u = 0.f, v = 0.f; // barycentric coordinates (w = 1 - u - v)
      uint32_t tri = 0; // triangle index (indices[3*tri..3*tri+2] in the source arrays)
   };

   // vertices/indices must outlive the BVH (referenced, not copied); triangle i has
   // vertices indices[3i], indices[3i+1], indices[3i+2]
   BakeBvh(const vector<Vertex3D_NoTex2> &vertices, const vector<uint32_t> &indices);

   // Closest hit within t < maxDist, false when missed.
   // When skip is given, triangles with a nonzero skip[tri] byte never intersect:
   // the bake's transmission approximation — transparent-material triangles are fully
   // transmitting (no attenuation/tint, documented coarse choice of design 5.4)
   bool Intersect(const Vertex3Ds &ro, const Vertex3Ds &rd, const float maxDist, Hit &hit, const vector<uint8_t> *skip = nullptr) const;
   // Any hit within t < maxDist (shadow ray early-out), false when the segment is clear
   bool Occluded(const Vertex3Ds &ro, const Vertex3Ds &rd, const float maxDist, const vector<uint8_t> *skip = nullptr) const;

   size_t GetNodeCount() const { return m_nodes.size(); }
   size_t GetTriangleCount() const { return m_triIndices.size(); }

   // GPU compute export: nodes packed as vec4 pairs — (bmin.xyz, leftOrTriStart as uint bits),
   // (bmax.xyz, rightOrTriCount as uint bits) where leaves have the high bit of the second info
   // word set — plus the spatially reordered triangle indices referenced by leaf ranges.
   void ExportGpuData(vector<float> &nodeData, vector<uint32_t> &triIndices) const;

private:
   struct Node
   {
      float boundsMin[3];
      float boundsMax[3];
      uint32_t childLeft = 0; // inner nodes: left child node index
      uint32_t childRight = 0; // inner nodes: right child node index
      uint32_t triStart = 0; // leaves: start of the triangle range in m_triIndices
      uint32_t triCount = 0; // leaves: triangle count, 0 for inner nodes
   };

   const vector<Vertex3D_NoTex2> &m_vertices;
   const vector<uint32_t> &m_indices;
   vector<Node> m_nodes;
   vector<uint32_t> m_triIndices; // triangle indices reordered spatially, leaves reference ranges

   uint32_t BuildNode(uint32_t start, uint32_t count, vector<Vertex3Ds> &centroids, vector<uint32_t> &triOrder, uint32_t depth);
   bool IntersectTri(const uint32_t tri, const Vertex3Ds &ro, const Vertex3Ds &rd, const float maxDist, Hit &hit) const;
};
