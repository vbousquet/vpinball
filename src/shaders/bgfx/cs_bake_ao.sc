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
BUFFER_RO(bu_texels, vec4, 0); // 3 entries/texel: (x,y,z,validFlag), (nx,ny,nz,partIndex), (tu,tv,-,-)
BUFFER_RO(bu_vertices, vec4, 1); // 2 entries/vertex: (x,y,z,tu), (nx,ny,nz,tv)
BUFFER_RO(bu_triangles, vec4, 2); // 1 entry/triangle: uint bits (ia, ib, ic, partIndex)
BUFFER_RO(bu_triIndices, vec4, 3); // BVH triangle reordering, 4 uints packed per entry
BUFFER_RO(bu_nodes, vec4, 4); // 2 entries/node: (bmin.xyz, leftOrTriStart), (bmax.xyz, leafBit|rightOrTriCount)
BUFFER_RO(bu_parts, vec4, 5); // 2 entries/part: (opacity, alphaTest, baseRect, occluder), (materialIndex, ormRect, unused, unused)
BUFFER_RO(bu_textureRects, vec4, 6); // 1 entry/rect: (x0, y0, width, height) in texture atlas texels
BUFFER_RO(bu_materials, vec4, 7); // 1 entry/material: (transmission, linearBaseRGB)

IMAGE2D_RO(u_textureAtlas, rgba8, 9); // linear RGB + linear alpha occluder texture atlas
IMAGE2D_RW(u_accum, rgba32f, 10); // (visibilitySum, bentXSum, bentYSum, bentZSum)

#include "bake_ray.sh"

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

NUM_THREADS(8, 8, 1)
void main()
{
   ivec2 pixel = ivec2(gl_GlobalInvocationID.xy);
   int width = int(u_bakeParams1.x);
   int height = int(u_bakeParams1.y);
   if (pixel.x >= width || pixel.y >= height)
      return;
   uint pixelIndex = uint(pixel.y * width + pixel.x);

   vec4 texel0 = bu_texels[pixelIndex * 3u];
   if (texel0.w < 0.5)
      return; // not a receiver texel
   vec4 texel1 = bu_texels[pixelIndex * 3u + 1u];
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
   uint sequenceHash = bakeHash32(seed ^ 0xc2b2ae3du);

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
      float u1 = float(bakeReverseBits32(ordered)) * (1.0 / 4294967296.0);
      float u2 = fract((float(sequenceSample) + 0.5) / float(hemisphereSamples) + bakeHashFloat01(sequenceHash ^ 0xa0761d64u));
      float cosTheta = sqrt(1.0 - u1);
      float sinTheta = sqrt(u1);
      float phi = 2.0 * 3.14159265358979 * u2;
      float cp = cos(phi);
      float sp = sin(phi);
      vec3 dir = tangent * (sinTheta * cp) + bitangent * (sinTheta * sp) + nrm * cosTheta;
      float transmission = bakeShadowTransmittance(origin, dir, maxDistance);
      visibility += transmission;
      bent += dir * transmission;
   }

   vec4 prev = u_bakeParams1.w > 0.5 ? vec4_splat(0.0) : imageLoad(u_accum, pixel);
   imageStore(u_accum, pixel, prev + vec4(visibility, bent.x, bent.y, bent.z));
}
