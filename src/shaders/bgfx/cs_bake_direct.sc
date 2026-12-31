// license:GPLv3+

// GPU port of the CPU direct-light visibility bake (BakeDirectLighting.cpp). Each receiver
// texel ranks its influencing static PBR lights, evaluates them in descending contribution
// order, omits quantized-white visibility (the runtime missing-slot fallback), and writes the
// four strongest occluded slot records. Candidate evaluation is bounded to the same worst-case
// budget of 64 visibility rays per texel as the CPU reference.
//
// The CPU's 64-bit hash sequences are represented by decorrelated 32-bit hashes here, so exact
// emitter sample rotations differ while the integration statistics and convergence rules match.

#include "bgfx_compute.sh"

uniform vec4 u_directParams0; // x: atlasWidth, y: atlasHeight, z: first row of this dispatch, w: row count
uniform vec4 u_directParams1; // x: surfaceBias, y: baked light count, z/w: unused

// Scene data, all flat arrays indexed manually (typed buffers, portable across backends):
BUFFER_RO(bu_texels, vec4, 0); // 3 entries/texel: (x,y,z,validFlag), (nx,ny,nz,receiverPartIndex), (tu,tv,-,-)
BUFFER_RO(bu_vertices, vec4, 1); // 2 entries/vertex: (x,y,z,tu), (nx,ny,nz,tv)
BUFFER_RO(bu_triangles, vec4, 2); // 1 entry/triangle: uint bits (ia, ib, ic, partIndex)
BUFFER_RO(bu_triIndices, vec4, 3); // BVH triangle reordering, 4 uints packed per entry
BUFFER_RO(bu_nodes, vec4, 4); // 2 entries/node: (bmin.xyz, leftOrTriStart), (bmax.xyz, leafBit|rightOrTriCount)
BUFFER_RO(bu_parts, vec4, 5); // 2 entries/part: (opacity, alphaTest, baseRect, occluder), (materialIndex, ormRect, unused, unused)
BUFFER_RO(bu_textureRects, vec4, 6); // 1 entry/rect: (x0, y0, width, height) in texture atlas texels
BUFFER_RO(bu_materials, vec4, 7); // 1 entry/material: (transmission, linearBaseRGB)
BUFFER_RO(bu_lights, vec4, 8); // 2 entries/light: (pos.xyz, emitterRadius), (intensityTimesColorLuminance, falloff, unused, unused)

IMAGE2D_RO(u_textureAtlas, rgba8, 9); // linear RGB + linear alpha occluder texture atlas
IMAGE2D_WO(u_lightIndices, rgba8, 11); // atlas-sized RGBA8 slot light indices (light index + 1)
IMAGE2D_WO(u_lightVisibility, rgba8, 12); // 2x2-subtexel RGBA8 spectral slot visibility
IMAGE2D_WO(u_directStats, rgba8, 13); // per texel: (visibility rays, evaluated lights, influencing lights, unused)

#include "bake_ray.sh"

vec3 bakeRotateQuat(vec4 q, vec3 v)
{
   vec3 u = cross(q.xyz, v);
   vec3 uu = cross(q.xyz, u);
   return v + 2.0 * (q.w * u + uu);
}

vec4 bakeRotationFromSeed(uint seed)
{
   float u1 = bakeHashFloat01(seed);
   float u2 = bakeHashFloat01(seed ^ 0x85ebca6bu);
   float u3 = bakeHashFloat01(seed ^ 0xc2b2ae35u);
   float a = sqrt(1.0 - u1);
   float b = sqrt(u1);
   float p2 = 2.0 * 3.14159265358979 * u2;
   float p3 = 2.0 * 3.14159265358979 * u3;
   return vec4(a * sin(p2), a * cos(p2), b * sin(p3), b * cos(p3));
}

vec3 bakeFibonacciSphere(uint index, uint count)
{
   float z = 1.0 - 2.0 * (float(index) + 0.5) / float(count);
   float r = sqrt(max(0.0, 1.0 - z * z));
   float phi = float(index) * 2.39996322972865332;
   return vec3(r * cos(phi), r * sin(phi), z);
}

// Weight used to rank static lights for one receiver texel, matching BakeTexel.
float bakeLightWeight(uint lightIndex, vec3 texelPos, vec3 texelNormal)
{
   vec4 light0 = bu_lights[lightIndex * 2u];
   vec4 light1 = bu_lights[lightIndex * 2u + 1u];
   vec3 d = light0.xyz - texelPos;
   float dist2 = dot(d, d);
   float range = max(light1.y, 1e-4);
   if (dist2 <= 1e-8 || dist2 >= range * range)
      return 0.0;
   float invDist = 1.0 / sqrt(dist2);
   float sideWeight = abs(dot(d, texelNormal) * invDist);
   if (sideWeight <= 1e-5)
      return 0.0;
   float rangeRatio = dist2 / (range * range);
   float x = clamp(1.0 - rangeRatio * rangeRatio, 0.0, 1.0);
   return light1.x * sideWeight * (x * x / dist2);
}

// Integrate one light's spherical emitter through the spectral crossing kernel. Point lights
// cost one ray; emitters use a deterministic bit-reversed Fibonacci sequence with the CPU's
// fully-converged early out after eight samples.
vec3 bakeSampleLightVisibility(uint lightIndex, vec3 texelPos, vec3 texelNormal, uint receiverPartIndex, vec2 texelUV, uint seed, float surfaceBias, out uint rayCount)
{
   vec4 light0 = bu_lights[lightIndex * 2u];
   float emitterRadius = light0.w;
   uint sampleCount = emitterRadius > 1e-5 ? 16u : 1u;
   vec4 rotation = bakeRotationFromSeed(seed ^ 0x3f84d5b5u);
   vec3 visibility = vec3_splat(0.0);
   // Light reaching the back face of the receiver sheet is filtered by the sheet at the texel
   // (infinitely thin: entry and exit coincide) — the physical core of backlit printed plastics.
   vec3 sheetTransmission = bakeReceiverSheetTransmission(receiverPartIndex, texelUV);
   uint rays = 0u;

   for (uint sampleIndex = 0u; sampleIndex < 16u; sampleIndex++)
   {
      if (sampleIndex >= sampleCount)
         break;
      vec3 sphere = vec3_splat(0.0);
      if (sampleCount != 1u)
      {
         uint ordered = bakeReverseBits32(sampleIndex) >> 28u; // log2(16) prefix reversal
         sphere = bakeFibonacciSphere(ordered, sampleCount);
         sphere = bakeRotateQuat(rotation, sphere);
      }
      vec3 emitter = light0.xyz + emitterRadius * sphere;
      vec3 w = emitter - texelPos;
      float dist2 = dot(w, w);
      if (dist2 <= 1e-8)
         continue;
      float dist = sqrt(dist2);
      w /= dist;

      float ndotl = dot(texelNormal, w);
      bool backSide = ndotl < 0.0;
      vec3 origin = backSide ? texelPos + w * surfaceBias : texelPos + texelNormal * surfaceBias;
      uint skipPart = backSide ? receiverPartIndex : 0xffffffffu;
      // Stop just short of the emitter: the light source itself is not an occluder.
      vec3 sampleVisibility = bakeShadowSpectralTransmittance(origin, w, max(dist - 1.0, 0.0), skipPart);
      visibility += backSide ? sampleVisibility * sheetTransmission : sampleVisibility;
      rays++;

      // The bit-reversed Fibonacci sequence covers the emitter at every power-of-two prefix.
      // Fully open or fully occluded texels usually converge before the complete integration.
      if (sampleCount == 16u && sampleIndex == 7u
         && ((visibility.r == 0.0 && visibility.g == 0.0 && visibility.b == 0.0) || (visibility.r == 8.0 && visibility.g == 8.0 && visibility.b == 8.0)))
         break;
   }

   rayCount = rays;
   return rays != 0u ? clamp(visibility / float(rays), vec3_splat(0.0), vec3_splat(1.0)) : vec3_splat(0.0);
}

ivec2 bakeVisibilityPixel(ivec2 pixel, uint slot)
{
   return ivec2(pixel.x * 2 + int(slot & 1u), pixel.y * 2 + int(slot >> 1u));
}

vec3 bakeQuantizeVisibility(vec3 visibility)
{
   return floor(clamp(visibility, vec3_splat(0.0), vec3_splat(1.0)) * 255.0 + 0.5) * (1.0 / 255.0);
}

NUM_THREADS(8, 8, 1)
void main()
{
   ivec2 pixel = ivec2(gl_GlobalInvocationID.xy);
   int width = int(u_directParams0.x);
   int height = int(u_directParams0.y);
   pixel.y += int(u_directParams0.z);
   if (pixel.x >= width || pixel.y >= height || int(gl_GlobalInvocationID.y) >= int(u_directParams0.w))
      return;
   uint pixelIndex = uint(pixel.y * width + pixel.x);

   // CPU-initialized output equivalence: no indices and white visibility everywhere.
   for (uint initSlot = 0u; initSlot < 4u; initSlot++)
      imageStore(u_lightVisibility, bakeVisibilityPixel(pixel, initSlot), vec4_splat(1.0));

   vec4 texel0 = bu_texels[pixelIndex * 3u];
   if (texel0.w < 0.5)
   {
      imageStore(u_lightIndices, pixel, vec4_splat(0.0));
      imageStore(u_directStats, pixel, vec4_splat(0.0));
      return;
   }

   vec4 texel1 = bu_texels[pixelIndex * 3u + 1u];
   vec4 texel2 = bu_texels[pixelIndex * 3u + 2u];
   vec3 texelPos = texel0.xyz;
   vec3 texelNormal = texel1.xyz;
   uint receiverPartIndex = uint(texel1.w);
   float surfaceBias = u_directParams1.x;
   uint lightCount = uint(u_directParams1.y);

   uint influencingLightCount = 0u;
   for (uint lightIndex = 0u; lightIndex < lightCount; lightIndex++)
      if (bakeLightWeight(lightIndex, texelPos, texelNormal) > 1e-8)
         influencingLightCount++;

   vec4 lightIds = vec4_splat(0.0);
   uint slot = 0u;
   uint raysUsed = 0u;
   uint evaluatedLightCount = 0u;

   // Selection-sort one candidate at a time. This avoids large per-thread candidate arrays while
   // preserving the CPU ordering exactly: descending weight, ties ascending light index.
   float lastWeight = 3.402823466e+38;
   int lastIndex = -1;
   for (uint iteration = 0u; iteration < 255u && slot < 4u && raysUsed < 64u; iteration++)
   {
      int bestIndex = -1;
      float bestWeight = 0.0;
      for (uint lightIndex = 0u; lightIndex < lightCount; lightIndex++)
      {
         float weight = bakeLightWeight(lightIndex, texelPos, texelNormal);
         int signedIndex = int(lightIndex);
         bool afterLast = weight < lastWeight || (weight == lastWeight && signedIndex > lastIndex);
         bool better = bestIndex < 0 || weight > bestWeight || (weight == bestWeight && signedIndex < bestIndex);
         if (weight > 1e-8 && afterLast && better)
         {
            bestWeight = weight;
            bestIndex = signedIndex;
         }
      }
      if (bestIndex < 0)
         break;
      lastWeight = bestWeight;
      lastIndex = bestIndex;

      uint selectedLightIndex = uint(bestIndex);
      vec4 light0 = bu_lights[selectedLightIndex * 2u];
      uint maxRays = light0.w > 1e-5 ? 16u : 1u;
      if (raysUsed + maxRays <= 64u)
      {
         uint seed = (pixelIndex + 1u) ^ ((selectedLightIndex + 1u) * 0x7f4a7c15u);
         uint rays = 0u;
         vec3 visibility = bakeSampleLightVisibility(selectedLightIndex, texelPos, texelNormal, receiverPartIndex, texel2.xy, seed, surfaceBias, rays);
         evaluatedLightCount++;
         raysUsed += rays;

         vec3 quantized = bakeQuantizeVisibility(visibility);
         if (quantized.r != 1.0 || quantized.g != 1.0 || quantized.b != 1.0)
         {
            float encodedId = float(selectedLightIndex + 1u) * (1.0 / 255.0);
            if (slot == 0u)
               lightIds.x = encodedId;
            else if (slot == 1u)
               lightIds.y = encodedId;
            else if (slot == 2u)
               lightIds.z = encodedId;
            else
               lightIds.w = encodedId;
            imageStore(u_lightVisibility, bakeVisibilityPixel(pixel, slot), vec4(quantized, 1.0));
            slot++;
         }
      }
   }

   imageStore(u_lightIndices, pixel, lightIds);
   imageStore(u_directStats, pixel, vec4(float(raysUsed) * (1.0 / 255.0), float(evaluatedLightCount) * (1.0 / 255.0), float(influencingLightCount) * (1.0 / 255.0), 1.0));
}
