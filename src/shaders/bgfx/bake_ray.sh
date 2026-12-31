// license:GPLv3+

#ifndef BAKE_RAY_SH_HEADER_GUARD
#define BAKE_RAY_SH_HEADER_GUARD

// Shared GPU bake traversal and transmission kernels. The including shader must declare the
// scene buffers/images documented in cs_bake_ao.sc before including this file. This is a
// statistical GPU port of the CPU kernels in BakeEnvironmentAO.cpp; exact sample hashes differ,
// but traversal, crossing transmission, and receiver self-shadow handling mirror it.

uint bakeHash32(uint x)
{
   x ^= x >> 16u;
   x *= 0x7feb352du;
   x ^= x >> 15u;
   x *= 0x846ca68bu;
   x ^= x >> 16u;
   return x;
}

float bakeHashFloat01(uint x)
{
   return float(bakeHash32(x) >> 8) * (1.0 / 16777216.0);
}

uint bakeReverseBits32(uint x)
{
   x = ((x & 0xaaaaaaaau) >> 1u) | ((x & 0x55555555u) << 1u);
   x = ((x & 0xccccccccu) >> 2u) | ((x & 0x33333333u) << 2u);
   x = ((x & 0xf0f0f0f0u) >> 4u) | ((x & 0x0f0f0f0fu) << 4u);
   x = ((x & 0xff00ff00u) >> 8u) | ((x & 0x00ff00ffu) << 8u);
   return (x >> 16u) | (x << 16u);
}

uint bakeTriIndexAt(uint i)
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
bool bakeRayBox(vec3 bmin, vec3 bmax, vec3 ro, vec3 invDir, out float nearT, out float farT)
{
   vec3 t0 = (bmin - ro) * invDir;
   vec3 t1 = (bmax - ro) * invDir;
   vec3 tmin = min(t0, t1);
   vec3 tmax = max(t0, t1);
   nearT = max(max(tmin.x, tmin.y), tmin.z);
   farT = min(min(tmax.x, tmax.y), tmax.z);
   return farT >= nearT;
}

struct BakeHit
{
   float dist;
   float u;
   float v;
   uint tri;
};

bool bakeIntersectTri(uint tri, vec3 ro, vec3 rd, float maxDist, inout BakeHit hit)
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
bool bakeBvhIntersect(vec3 ro, vec3 rd, float maxDist, inout BakeHit hit)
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
   if (!bakeRayBox(node0.xyz, node1.xyz, ro, invDir, nearT, farT) || nearT >= hit.dist || farT < 0.0)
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
            uint tri = bakeTriIndexAt(triStart + i);
            if (bakeIntersectTri(tri, ro, rd, hit.dist, hit))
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
      bool hitLeft = bakeRayBox(ln0.xyz, ln1.xyz, ro, invDir, leftNear, leftFar) && leftNear < hit.dist && leftFar >= 0.0;
      bool hitRight = bakeRayBox(rn0.xyz, rn1.xyz, ro, invDir, rightNear, rightFar) && rightNear < hit.dist && rightFar >= 0.0;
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

vec3 bakeShadingNormalAtHit(BakeHit hit)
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

vec2 bakeHitUV(BakeHit hit)
{
   vec4 triData = bu_triangles[hit.tri];
   uint ia = floatBitsToUint(triData.x);
   uint ib = floatBitsToUint(triData.y);
   uint ic = floatBitsToUint(triData.z);
   float w = 1.0 - hit.u - hit.v;
   float u = w * bu_vertices[ia * 2u].w + hit.u * bu_vertices[ib * 2u].w + hit.v * bu_vertices[ic * 2u].w;
   float v = w * bu_vertices[ia * 2u + 1u].w + hit.u * bu_vertices[ib * 2u + 1u].w + hit.v * bu_vertices[ic * 2u + 1u].w;
   return vec2(u, v);
}

// Bilinear sample of the rect-atlas copy of an occluder texture, repeat addressing, matching
// the CPU reference (texel centers, clamped edge texels after wrapping inside the texture rect).
// The atlas stores linear RGB bytes and linear alpha bytes.
vec4 bakeSampleTextureRect(int rectIndex, float u, float v)
{
   vec4 rect = bu_textureRects[uint(rectIndex)];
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
   vec4 c00 = imageLoad(u_textureAtlas, ivec2(rx + int(xx0), ry + int(yy0)));
   vec4 c10 = imageLoad(u_textureAtlas, ivec2(rx + int(x1), ry + int(yy0)));
   vec4 c01 = imageLoad(u_textureAtlas, ivec2(rx + int(xx0), ry + int(y1)));
   vec4 c11 = imageLoad(u_textureAtlas, ivec2(rx + int(x1), ry + int(y1)));
   return (c00 * (1.0 - tx) + c10 * tx) * (1.0 - ty) + (c01 * (1.0 - tx) + c11 * tx) * ty;
}

float bakeCoverageAtHit(BakeHit hit)
{
   vec4 triData = bu_triangles[hit.tri];
   uint partIndex = floatBitsToUint(triData.w);
   vec4 part = bu_parts[partIndex * 2u];
   if (part.w < 0.5)
      return 0.0; // non-occluder span: fully transmitting
   float coverage = clamp(part.x, 0.0, 1.0);
   int rectIndex = int(part.z);
   if (rectIndex >= 0)
   {
      vec2 uv = bakeHitUV(hit);
      float texCoverage = bakeSampleTextureRect(rectIndex, uv.x, uv.y).a;
      if (part.y > 0.0)
         texCoverage = texCoverage < part.y ? 0.0 : 1.0;
      coverage *= texCoverage;
   }
   return clamp(coverage, 0.0, 1.0);
}

// Achromatic passed fraction of one geometry crossing for scalar ambient occlusion, port of the
// transmission-aware pass in BakeEnvironmentAO::ShadowTransmittance: texture alpha punches holes
// for the cutout part while the covered part still passes the transmitted fraction of the material.
// For materials without transmission this reduces exactly to the legacy geometric coverage.
float bakePassFractionAtHit(BakeHit hit)
{
   vec4 triData = bu_triangles[hit.tri];
   uint partIndex = floatBitsToUint(triData.w);
   vec4 part0 = bu_parts[partIndex * 2u];
   if (part0.w < 0.5)
      return 1.0; // non-occluder span: fully passing
   float materialCoverage = clamp(part0.x, 0.0, 1.0);
   vec4 part1 = bu_parts[partIndex * 2u + 1u];
   float materialTransmission = 0.0;
   int materialIndex = int(part1.x);
   if (materialIndex >= 0)
      materialTransmission = clamp(bu_materials[uint(materialIndex)].x, 0.0, 1.0);
   vec2 uv = bakeHitUV(hit);
   float textureCoverage = 1.0;
   int rectIndex = int(part0.z);
   if (rectIndex >= 0)
   {
      textureCoverage = bakeSampleTextureRect(rectIndex, uv.x, uv.y).a;
      if (part0.y > 0.0)
         textureCoverage = textureCoverage < part0.y ? 0.0 : 1.0;
   }
   if (materialTransmission <= 0.0)
      return 1.0 - clamp(materialCoverage * textureCoverage, 0.0, 1.0);
   float transmissionMask = 1.0;
   int ormRectIndex = int(part1.y);
   if (ormRectIndex >= 0)
      transmissionMask = bakeSampleTextureRect(ormRectIndex, uv.x, uv.y).a;
   float sheetPass = clamp((1.0 - materialCoverage) + materialCoverage * materialTransmission * transmissionMask, 0.0, 1.0);
   return clamp((1.0 - textureCoverage) + textureCoverage * sheetPass, 0.0, 1.0);
}

// Spectral transmission of one geometry crossing, port of TransmissionAtHit. Texture/material
// alpha is coverage. Covered texels transmit material tint * texture tint * thin-surface
// transmission * ORM-alpha mask; uncovered texels transmit white.
// Sheet transmission at one surface point, factored out of the ray-hit version so the same
// evaluation serves receiver texels (direct-light backside filtering of backlit sheets).
vec3 bakeSheetTransmissionAtUV(uint partIndex, vec2 uv)
{
   vec4 part0 = bu_parts[partIndex * 2u];
   vec4 part1 = bu_parts[partIndex * 2u + 1u];

   float materialCoverage = clamp(part0.x, 0.0, 1.0);
   float materialTransmission = 0.0;
   vec3 tint = vec3_splat(1.0);
   int materialIndex = int(part1.x);
   if (materialIndex >= 0)
   {
      vec4 material = bu_materials[uint(materialIndex)];
      materialTransmission = clamp(material.x, 0.0, 1.0);
      tint = material.yzw;
   }

   float textureCoverage = 1.0;
   int baseRectIndex = int(part0.z);
   if (baseRectIndex >= 0)
   {
      vec4 rgba = bakeSampleTextureRect(baseRectIndex, uv.x, uv.y);
      textureCoverage = rgba.a;
      if (part0.y > 0.0)
         textureCoverage = textureCoverage < part0.y ? 0.0 : 1.0;
      tint *= rgba.rgb;
   }

   float transmissionMask = 1.0;
   int ormRectIndex = int(part1.y);
   if (ormRectIndex >= 0)
      transmissionMask = bakeSampleTextureRect(ormRectIndex, uv.x, uv.y).a;

   // Texture alpha is cutout geometry (holes pass unfiltered); material opacity is sheet
   // translucency, whose transmitted fraction is filtered by the sheet tint like transmission is.
   float sheetTransmission = clamp(materialTransmission * transmissionMask, 0.0, 1.0);
   float sheetPass = clamp((1.0 - materialCoverage) + materialCoverage * sheetTransmission, 0.0, 1.0);
   vec3 transmittedTint = clamp(tint * sheetPass, vec3_splat(0.0), vec3_splat(1.0));
   return vec3_splat(1.0 - textureCoverage) + textureCoverage * transmittedTint;
}

vec3 bakeTransmissionAtHit(BakeHit hit)
{
   vec4 triData = bu_triangles[hit.tri];
   uint partIndex = floatBitsToUint(triData.w);
   vec4 part0 = bu_parts[partIndex * 2u];
   if (part0.w < 0.5)
      return vec3_splat(1.0);
   return bakeSheetTransmissionAtUV(partIndex, bakeHitUV(hit));
}

// Sheet transmission of a receiver at one of its texels, with the legacy passthrough for sheets
// that do not physically transmit: opaque receivers keep their two-sided lighting unfiltered.
vec3 bakeReceiverSheetTransmission(uint partIndex, vec2 uv)
{
   vec4 part0 = bu_parts[partIndex * 2u];
   vec4 part1 = bu_parts[partIndex * 2u + 1u];
   float coverage = clamp(part0.x, 0.0, 1.0);
   float mtrans = 0.0;
   int materialIndex = int(part1.x);
   if (materialIndex >= 0)
      mtrans = clamp(bu_materials[uint(materialIndex)].x, 0.0, 1.0);
   if (mtrans <= 0.0 && coverage >= 1.0)
      return vec3_splat(1.0);
   return bakeSheetTransmissionAtUV(partIndex, uv);
}

// Scalar transmission used by environment AO, port of BakeEnvironmentAO::ShadowTransmittance.
float bakeShadowTransmittance(vec3 ro, vec3 rd, float maxDistance)
{
   const float stepEpsilon = 1e-3;
   const float transmittanceEpsilon = 0.01;
   float transmittance = 1.0;
   float remaining = maxDistance;
   for (int crossing = 0; crossing < 8 && remaining > stepEpsilon * 2.0 && transmittance > transmittanceEpsilon; crossing++)
   {
      BakeHit hit;
      hit.dist = remaining;
      hit.u = 0.0;
      hit.v = 0.0;
      hit.tri = 0u;
      if (!bakeBvhIntersect(ro, rd, remaining, hit))
         break;
      if (hit.dist <= stepEpsilon)
      {
         vec3 hitN = bakeShadingNormalAtHit(hit);
         if (dot(rd, hitN) >= 0.0)
         {
            ro += rd * stepEpsilon;
            remaining -= stepEpsilon;
            continue;
         }
      }
      transmittance *= bakePassFractionAtHit(hit);
      if (transmittance <= transmittanceEpsilon)
         return 0.0;
      float advance = hit.dist + stepEpsilon;
      ro += rd * advance;
      remaining -= advance;
   }
   return clamp(transmittance, 0.0, 1.0);
}

// Spectral transmission used by direct lighting, port of ShadowSpectralTransmittance.
vec3 bakeShadowSpectralTransmittance(vec3 ro, vec3 rd, float maxDistance, uint skipPartIndex)
{
   vec3 transmittance = vec3_splat(1.0);
   if (maxDistance <= 0.0)
      return transmittance;

   const float stepEpsilon = 1e-3;
   const float transmittanceEpsilon = 0.01;
   float remaining = maxDistance;
   bool receiverSkipped = false;
   for (int crossing = 0; crossing < 8 && remaining > stepEpsilon * 2.0 && max(transmittance.r, max(transmittance.g, transmittance.b)) > transmittanceEpsilon; crossing++)
   {
      BakeHit hit;
      hit.dist = remaining;
      hit.u = 0.0;
      hit.v = 0.0;
      hit.tri = 0u;
      if (!bakeBvhIntersect(ro, rd, remaining, hit))
         break;
      vec4 triData = bu_triangles[hit.tri];
      uint hitPartIndex = floatBitsToUint(triData.w);
      if (!receiverSkipped && skipPartIndex != 0xffffffffu && hitPartIndex == skipPartIndex)
      {
         // Direct-light rays toward the back side of a receiver cross that receiver once without
         // blocking it: legacy lighting lights both sides of a surface. The receiver sheet still
         // filters its own backside lighting, but at the texel level (the light-biased ray never
         // re-intersects a flat sheet). Other parts (and re-entry) occlude normally.
         float advance = hit.dist + stepEpsilon;
         ro += rd * advance;
         remaining -= advance;
         receiverSkipped = true;
         continue;
      }
      if (hit.dist <= stepEpsilon)
      {
         vec3 hitN = bakeShadingNormalAtHit(hit);
         if (dot(rd, hitN) >= 0.0)
         {
            ro += rd * stepEpsilon;
            remaining -= stepEpsilon;
            continue;
         }
      }

      transmittance *= bakeTransmissionAtHit(hit);
      if (max(transmittance.r, max(transmittance.g, transmittance.b)) <= transmittanceEpsilon)
         return vec3_splat(0.0);
      float advance = hit.dist + stepEpsilon;
      ro += rd * advance;
      remaining -= advance;
   }
   return clamp(transmittance, vec3_splat(0.0), vec3_splat(1.0));
}

#endif // BAKE_RAY_SH_HEADER_GUARD
