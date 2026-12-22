// license:GPLv3+

// GPU port of the CPU environment-AO bake kernel (BakeEnvironmentAO.cpp): hemisphere
// sampling of receiver texels against the scene BVH, with crossing transmission through
// translucent/alpha-tested occluders. One invocation per atlas texel, one dispatch per
// 8-sample chunk; results accumulate in a RGBA32F image (single writer per texel per
// dispatch, dispatches strictly ordered, so the read-modify-write accumulation is safe).
//
// The 64-bit integer hash sequences of the CPU reference are re-expressed with a 32-bit
// integer hash (lowbias32): the sequence structure is identical but exact sample values
// differ, so GPU output matches the CPU statistically, not bitwise.

#include "bgfx_compute.sh"

uniform vec4 u_bakeParams0; // x: firstSample, y: hemisphereSamples, z: maxDistance, w: surfaceBias
uniform vec4 u_bakeParams1; // x: atlasWidth, y: atlasHeight, z: samplesPerChunk, w: firstChunk flag (overwrite instead of accumulate)

// Scene data, all flat arrays indexed manually (typed buffers, portable across backends):
BUFFER_RO(bu_texels, vec4, 0); // 2 entries/texel: (x,y,z,validFlag), (nx,ny,nz,unused)
BUFFER_RO(bu_vertices, vec4, 1); // 2 entries/vertex: (x,y,z,tu), (nx,ny,nz,tv)
BUFFER_RO(bu_triangles, vec4, 2); // 1 entry/triangle: uint bits (ia, ib, ic, partIndex)
BUFFER_RO(bu_triIndices, vec4, 3); // BVH triangle reordering, 4 uints packed per entry
BUFFER_RO(bu_nodes, vec4, 4); // 2 entries/node: (bmin.xyz, leftOrTriStart), (bmax.xyz, leafBit|rightOrTriCount)
BUFFER_RO(bu_parts, vec4, 5); // 1 entry/part: (opacity, alphaTestValue, alphaRectIndex, occluderFlag)
BUFFER_RO(bu_alphaRects, vec4, 6); // 1 entry/rect: (x0, y0, width, height) in alpha atlas texels

IMAGE2D_RW(u_accum, rgba32f, 8); // (visibilitySum, bentXSum, bentYSum, bentZSum)
IMAGE2D_RO(u_alphaAtlas, rgba8, 7);

uint hash32(uint x)
{
   x ^= x >> 16u;
   x *= 0x7feb352du;
   x ^= x >> 15u;
   x *= 0x846ca68bu;
   x ^= x >> 16u;
   return x;
}

float hashFloat01(uint x)
{
   return float(hash32(x) >> 8) * (1.0 / 16777216.0);
}

uint reverseBits32(uint x)
{
   x = ((x & 0xaaaaaaaau) >> 1u) | ((x & 0x55555555u) << 1u);
   x = ((x & 0xccccccccu) >> 2u) | ((x & 0x33333333u) << 2u);
   x = ((x & 0xf0f0f0f0u) >> 4u) | ((x & 0x0f0f0f0fu) << 4u);
   x = ((x & 0xff00ff00u) >> 8u) | ((x & 0x00ff00ffu) << 8u);
   return (x >> 16u) | (x << 16u);
}

vec3 tangentBasisX(vec3 n, out vec3 t, out vec3 b)
{
   if (abs(n.z) < 0.999)
      t = vec3(n.y, -n.x, 0.0);
   else
      t = vec3(1.0, 0.0, 0.0);
   t = normalize(t);
   b = cross(n, t);
   return n;
}

uint triIndexAt(uint i)
{
   vec4 packed = bu_triIndices[i >> 2u];
   uint component = i & 3u;
   uint v = floatBitsToUint(packed.x);
   if (component == 1u)
      v = floatBitsToUint(packed.y);
   else if (component == 2u)
      v = floatBitsToUint(packed.z);
   else if (component == 3u)
      v = floatBitsToUint(packed.w);
   return v;
}

// Slab test of a ray against a node box. Matches the CPU reference implementation.
bool rayBox(vec3 bmin, vec3 bmax, vec3 ro, vec3 invDir, out float nearT, out float farT)
{
   vec3 t0 = (bmin - ro) * invDir;
   vec3 t1 = (bmax - ro) * invDir;
   vec3 tmin = min(t0, t1);
   vec3 tmax = max(t0, t1);
   nearT = max(max(tmin.x, tmin.y), tmin.z);
   farT = min(min(tmax.x, tmax.y), tmax.z);
   return farT >= nearT;
}

struct Hit
{
   float dist;
   float u;
   float v;
   uint tri;
};

bool intersectTri(uint tri, vec3 ro, vec3 rd, float maxDist, inout Hit hit)
{
   vec4 triData = bu_triangles[tri];
   uint ia = floatBitsToUint(triData.x);
   uint ib = floatBitsToUint(triData.y);
   uint ic = floatBitsToUint(triData.z);
   vec3 a = bu_vertices[ia * 2u].xyz;
   vec3 b = bu_vertices[ib * 2u].xyz;
   vec3 c = bu_vertices[ic * 2u].xyz;
   vec3 e1 = b - a;
   vec3 e2 = c - a;
   vec3 p = cross(rd, e2);
   float det = dot(e1, p);
   if (abs(det) < 1e-12)
      return false;
   float invDet = 1.0 / det;
   vec3 tv = ro - a;
   float u = dot(tv, p) * invDet;
   if (u < 0.0 || u > 1.0)
      return false;
   vec3 q = cross(tv, e1);
   float v = dot(rd, q) * invDet;
   if (v < 0.0 || u + v > 1.0)
      return false;
   float t = dot(e2, q) * invDet;
   if (t < 0.0 || t >= maxDist || t >= hit.dist)
      return false;
   hit.dist = t;
   hit.u = u;
   hit.v = v;
   hit.tri = tri;
   return true;
}

// Closest-hit ordered traversal, port of BakeBvh::Intersect (fixed-depth local stack).
bool bvhIntersect(vec3 ro, vec3 rd, float maxDist, inout Hit hit)
{
   vec3 invDir = vec3(
      rd.x != 0.0 ? 1.0 / rd.x : 3.402823466e+38,
      rd.y != 0.0 ? 1.0 / rd.y : 3.402823466e+38,
      rd.z != 0.0 ? 1.0 / rd.z : 3.402823466e+38);

   hit.dist = maxDist;
   bool found = false;

   uint stack[72];
   float stackT[72];
   int stackSize = 0;
   float nearT, farT;
   vec4 node0 = bu_nodes[0];
   vec4 node1 = bu_nodes[1];
   if (!rayBox(node0.xyz, node1.xyz, ro, invDir, nearT, farT) || nearT >= hit.dist || farT < 0.0)
      return false;
   stack[0] = 0u;
   stackT[0] = nearT;
   stackSize = 1;

   while (stackSize > 0)
   {
      stackSize--;
      uint nodeIndex = stack[stackSize];
      float nodeT = stackT[stackSize];
      if (nodeT >= hit.dist)
         continue;
      vec4 n0 = bu_nodes[nodeIndex * 2u];
      vec4 n1 = bu_nodes[nodeIndex * 2u + 1u];
      uint info0 = floatBitsToUint(n0.w);
      uint info1 = floatBitsToUint(n1.w);
      if ((info1 & 0x80000000u) != 0u)
      {
         // leaf: triStart in info0, count in low bits of info1
         uint triStart = info0;
         uint triCount = info1 & 0x7fffffffu;
         for (uint i = 0u; i < triCount; i++)
         {
            uint tri = triIndexAt(triStart + i);
            if (intersectTri(tri, ro, rd, hit.dist, hit))
               found = true;
         }
         continue;
      }
      uint left = info0;
      uint right = info1;
      vec4 ln0 = bu_nodes[left * 2u];
      vec4 ln1 = bu_nodes[left * 2u + 1u];
      vec4 rn0 = bu_nodes[right * 2u];
      vec4 rn1 = bu_nodes[right * 2u + 1u];
      float leftNear, leftFar, rightNear, rightFar;
      bool hitLeft = rayBox(ln0.xyz, ln1.xyz, ro, invDir, leftNear, leftFar) && leftNear < hit.dist && leftFar >= 0.0;
      bool hitRight = rayBox(rn0.xyz, rn1.xyz, ro, invDir, rightNear, rightFar) && rightNear < hit.dist && rightFar >= 0.0;
      if (hitLeft && hitRight)
      {
         if (stackSize < 70)
         {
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
      }
      else if (hitLeft)
      {
         if (stackSize < 71)
         {
            stack[stackSize] = left;
            stackT[stackSize] = leftNear;
            stackSize++;
         }
      }
      else if (hitRight)
      {
         if (stackSize < 71)
         {
            stack[stackSize] = right;
            stackT[stackSize] = rightNear;
            stackSize++;
         }
      }
   }
   return found;
}

vec3 shadingNormalAtHit(Hit hit)
{
   vec4 triData = bu_triangles[hit.tri];
   uint ia = floatBitsToUint(triData.x);
   uint ib = floatBitsToUint(triData.y);
   uint ic = floatBitsToUint(triData.z);
   float w = 1.0 - hit.u - hit.v;
   vec3 n = w * bu_vertices[ia * 2u + 1u].xyz + hit.u * bu_vertices[ib * 2u + 1u].xyz + hit.v * bu_vertices[ic * 2u + 1u].xyz;
   if (dot(n, n) < 1e-12)
   {
      vec3 a = bu_vertices[ia * 2u].xyz;
      vec3 b = bu_vertices[ib * 2u].xyz;
      vec3 c = bu_vertices[ic * 2u].xyz;
      n = cross(b - a, c - a);
   }
   return normalize(n);
}

// Bilinear alpha sample of the rect-atlas copy of an occluder texture, repeat addressing,
// matching SampleTextureAlpha in the CPU reference (texel centers, clamped edge texels
// after wrapping inside the texture's own rect).
float sampleAlphaRect(int rectIndex, float u, float v)
{
   vec4 rect = bu_alphaRects[uint(rectIndex)];
   float w = rect.z;
   float h = rect.w;
   float fu = fract(u) * w - 0.5;
   float fv = fract(v) * h - 0.5;
   float fx0 = floor(fu);
   float fy0 = floor(fv);
   float tx = fu - fx0;
   float ty = fv - fy0;
   // x0/y0 are in [-1, size-1] since frac() is in [0,1): offsetting by the texture size
   // once makes the wrapping positive-only, expressible with uint arithmetic.
   uint iw = uint(w);
   uint ih = uint(h);
   uint x0 = uint(int(fx0) + int(w));
   uint y0 = uint(int(fy0) + int(h));
   uint xx0 = x0 % iw;
   uint yy0 = y0 % ih;
   uint x1 = (x0 + 1u) % iw;
   uint y1 = (y0 + 1u) % ih;
   int rx = int(rect.x);
   int ry = int(rect.y);
   float a00 = imageLoad(u_alphaAtlas, ivec2(rx + int(xx0), ry + int(yy0))).r;
   float a10 = imageLoad(u_alphaAtlas, ivec2(rx + int(x1), ry + int(yy0))).r;
   float a01 = imageLoad(u_alphaAtlas, ivec2(rx + int(xx0), ry + int(y1))).r;
   float a11 = imageLoad(u_alphaAtlas, ivec2(rx + int(x1), ry + int(y1))).r;
   return (a00 * (1.0 - tx) + a10 * tx) * (1.0 - ty) + (a01 * (1.0 - tx) + a11 * tx) * ty;
}

float coverageAtHit(Hit hit)
{
   vec4 triData = bu_triangles[hit.tri];
   uint partIndex = floatBitsToUint(triData.w);
   vec4 part = bu_parts[partIndex];
   if (part.w < 0.5)
      return 0.0; // non-occluder span: fully transmitting
   float coverage = clamp(part.x, 0.0, 1.0);
   int rectIndex = int(part.z);
   if (rectIndex >= 0)
   {
      uint ia = floatBitsToUint(triData.x);
      uint ib = floatBitsToUint(triData.y);
      uint ic = floatBitsToUint(triData.z);
      float w = 1.0 - hit.u - hit.v;
      float u = w * bu_vertices[ia * 2u].w + hit.u * bu_vertices[ib * 2u].w + hit.v * bu_vertices[ic * 2u].w;
      float v = w * bu_vertices[ia * 2u + 1u].w + hit.u * bu_vertices[ib * 2u + 1u].w + hit.v * bu_vertices[ic * 2u + 1u].w;
      float texCoverage = sampleAlphaRect(rectIndex, u, v);
      if (part.y > 0.0)
         texCoverage = texCoverage < part.y ? 0.0 : 1.0;
      coverage *= texCoverage;
   }
   return clamp(coverage, 0.0, 1.0);
}

// Transmission of a shadow ray through the scene, port of BakeEnvironmentAO::ShadowTransmittance.
float shadowTransmittance(vec3 ro, vec3 rd, float maxDistance)
{
   const float stepEpsilon = 1e-3;
   const float transmittanceEpsilon = 0.01;
   float transmittance = 1.0;
   float remaining = maxDistance;
   for (int crossing = 0; crossing < 8 && remaining > stepEpsilon * 2.0 && transmittance > transmittanceEpsilon; crossing++)
   {
      Hit hit;
      hit.dist = remaining;
      hit.u = 0.0;
      hit.v = 0.0;
      hit.tri = 0u;
      if (!bvhIntersect(ro, rd, remaining, hit))
         break;
      if (hit.dist <= stepEpsilon)
      {
         vec3 hitN = shadingNormalAtHit(hit);
         if (dot(rd, hitN) >= 0.0)
         {
            ro += rd * stepEpsilon;
            remaining -= stepEpsilon;
            continue;
         }
      }
      float coverage = coverageAtHit(hit);
      transmittance *= 1.0 - coverage;
      if (transmittance <= transmittanceEpsilon)
         return 0.0;
      float advance = hit.dist + stepEpsilon;
      ro += rd * advance;
      remaining -= advance;
   }
   return clamp(transmittance, 0.0, 1.0);
}

NUM_THREADS(8, 8, 1)
void main()
{
   ivec2 pixel = ivec2(gl_GlobalInvocationID.xy);
   int width = int(u_bakeParams1.x);
   int height = int(u_bakeParams1.y);
   if (pixel.x >= width || pixel.y >= height)
      return;
   uint pixelIndex = uint(pixel.y * width + pixel.x);

   vec4 texel0 = bu_texels[pixelIndex * 2u];
   if (texel0.w < 0.5)
      return; // not a receiver texel
   vec4 texel1 = bu_texels[pixelIndex * 2u + 1u];
   vec3 pos = texel0.xyz;
   vec3 nrm = texel1.xyz;

   uint hemisphereSamples = uint(u_bakeParams0.y);
   uint firstSample = uint(u_bakeParams0.x);
   uint samplesPerChunk = uint(u_bakeParams1.z);
   float maxDistance = u_bakeParams0.z;
   float surfaceBias = u_bakeParams0.w;

   vec3 tangent, bitangent;
   tangentBasisX(nrm, tangent, bitangent);
   vec3 origin = pos + nrm * surfaceBias;

   uint seed = pixelIndex + 1u;
   uint sequenceHash = hash32(seed ^ 0xc2b2ae3du);

   float visibility = 0.0;
   vec3 bent = vec3_splat(0.0);

   for (uint smp = 0u; smp < samplesPerChunk; smp++)
   {
      uint sequenceSample = firstSample + smp;
      if (sequenceSample >= hemisphereSamples)
         break;
      // Permuted bit-reversal cosine hemisphere sequence, structure-identical to the CPU
      // reference but driven by a 32-bit hash (values differ, statistics match).
      uint mask = hemisphereSamples - 1u;
      uint ordered = (sequenceSample + sequenceHash) & mask;
      float u1 = float(reverseBits32(ordered)) * (1.0 / 4294967296.0);
      float u2 = fract((float(sequenceSample) + 0.5) / float(hemisphereSamples) + hashFloat01(sequenceHash ^ 0xa0761d64u));
      float cosTheta = sqrt(1.0 - u1);
      float sinTheta = sqrt(u1);
      float phi = 2.0 * 3.14159265358979 * u2;
      float cp = cos(phi);
      float sp = sin(phi);
      vec3 dir = tangent * (sinTheta * cp) + bitangent * (sinTheta * sp) + nrm * cosTheta;
      float transmission = shadowTransmittance(origin, dir, maxDistance);
      visibility += transmission;
      bent += dir * transmission;
   }

   vec4 prev = u_bakeParams1.w > 0.5 ? vec4_splat(0.0) : imageLoad(u_accum, pixel);
   imageStore(u_accum, pixel, prev + vec4(visibility, bent.x, bent.y, bent.z));
}
