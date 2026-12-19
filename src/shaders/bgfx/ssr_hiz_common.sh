// license:GPLv3+

// Shared helpers for the deterministic HiZ screen space reflection pipeline:
// - view space reconstruction from the depth prepass, matching the conventions of fs_pp_ssao
// - forward projection to the screen uvz space in which the HiZ marcher walks (post projective
//   space, in which straight view space lines stay straight, making screen space marching exact)
// - the HiZ cell crossing ray marcher (Uludag, GPU Pro 5) walking a min depth pyramid

#ifndef SSR_HIZ_COMMON_SH
#define SSR_HIZ_COMMON_SH

#ifdef STEREO
   uniform mat4 matProj[2];
   uniform mat4 matProjInv[2];
   #define mProj matProj[int(round(v_eye))]
   #define mProjInv matProjInv[int(round(v_eye))]
   // Varyings are not in scope inside functions once translated to HLSL: the eye index is passed
   // explicitly, named v_eye for the stereo matrix/texture macros to resolve (fs_pp_ssao pattern)
   #define SSR_EYE_PARAM , const float v_eye
   #define SSR_EYE_ARG , v_eye
#else
   uniform mat4 matProj;
   uniform mat4 matProjInv;
   #define mProj matProj
   #define mProjInv matProjInv
   #define SSR_EYE_PARAM
   #define SSR_EYE_ARG
#endif

vec3 ssrDepthToViewPos(const vec2 u, const float d SSR_EYE_PARAM)
{
   #if TEX_V_IS_UP
      const vec4 clip = vec4(u.x * 2.0 - 1.0, u.y * 2.0 - 1.0, d * 2.0 - 1.0, 1.0);
   #else
      const vec4 clip = vec4(u.x * 2.0 - 1.0, 1.0 - u.y * 2.0, d, 1.0);
   #endif
   const vec4 p = mul(mProjInv, clip);
   return p.xyz / p.w;
}

// Project a view space position to screen uv (0..1, y down as in the textures) and depth (0..1)
vec3 ssrViewToUvZ(const vec3 pos SSR_EYE_PARAM)
{
   const vec4 clip = mul(mProj, vec4(pos, 1.0));
   const vec3 ndc = clip.xyz / clip.w;
   #if TEX_V_IS_UP
      return vec3(ndc.x * 0.5 + 0.5, ndc.y * 0.5 + 0.5, ndc.z * 0.5 + 0.5);
   #else
      return vec3(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5, ndc.z);
   #endif
}

// Decode the view space normal stored in the depth prepass color attachment: xy is written after
// flipping the normal to face the viewer (z kept positive, see fs_depth), so z is reconstructed positive
vec3 ssrDecodeNormal(const vec2 nxy)
{
   return vec3(nxy, sqrt(saturate(1.0 - dot(nxy, nxy))));
}

// HiZ cell crossing ray marcher (Uludag, GPU Pro 5, with the cell crossing fix and the toward/away
// handling of the Stingray implementation). The march is performed in screen uvz space (uv in 0..1
// texture coordinates, z the depth buffer value) in which straight view space lines stay straight.
// hizTex is a min reduced depth pyramid. screenSize is the full resolution of the pyramid level 0.

#define HIZ_START_LEVEL 1.0
#define HIZ_STOP_LEVEL 0.0
#define HIZ_MAX_ITERATIONS 96

vec2 ssrHizCellCount(const float level, const vec2 screenSize)
{
   return floor(screenSize / exp2(level));
}

vec2 ssrHizCell(const vec2 pos, const vec2 cellCount)
{
   return floor(pos * cellCount);
}

vec3 ssrHizIntersectCellBoundary(const vec3 pos, const vec3 dir, const vec2 cellId, const vec2 cellCount, const vec2 crossStep, const vec2 crossOffset)
{
   const vec2 cellSize = 1.0 / cellCount;
   const vec2 planes = cellId / cellCount + cellSize * crossStep;
   const vec2 solutions = (planes - pos.xy) / dir.xy;
   vec3 intersectionPos = pos + dir * min(solutions.x, solutions.y);
   intersectionPos.xy += (solutions.x < solutions.y) ? vec2(crossOffset.x, 0.0) : vec2(0.0, crossOffset.y);
   return intersectionPos;
}

bool ssrHizCrossedCellBoundary(const vec2 cellIdA, const vec2 cellIdB)
{
   return int(cellIdA.x) != int(cellIdB.x) || int(cellIdA.y) != int(cellIdB.y);
}

// March the ray from uvz0 toward uvz1 against the min depth pyramid. Returns the final ray position
// in uvz space and a confidence in w (1 = hit inside the screen, 0 = left screen or iteration overflow).
// texStereoLodSample is a macro-like invocation passed by the caller since samplers can not be passed around
#define SSR_HIZ_SAMPLE(uv, lod) texStereoLod(tex_ssr_hiz, uv, lod).x

vec4 ssrHiZMarch(const vec3 uvz0, const vec3 uvz1, const vec2 screenSize, const float maxMipLevel, const float startJitter SSR_EYE_PARAM)
{
   vec3 dir = uvz1 - uvz0;
   if (abs(dir.z) < 0.000001)
      dir.z = 0.000001; // Avoid division by zero for rays parallel to the screen plane
   const vec3 v_z = dir / dir.z;

   float level = HIZ_START_LEVEL;
   const vec2 startCellCount = ssrHizCellCount(level, screenSize);
   // Snap the ray origin to the center of its start level cell (precision of the boundary intersections)
   vec3 ray = uvz0;
   ray.xy = floor(uvz0.xy * startCellCount) / startCellCount + 0.25 / startCellCount;

   vec2 crossStep = vec2(dir.x >= 0.0 ? 1.0 : -1.0, dir.y >= 0.0 ? 1.0 : -1.0);
   const vec2 crossOffset = crossStep * 0.00001;
   crossStep = saturate(crossStep);

   // Optional jitter of the start position along the ray inside the first cell, a leftover of the
   // stochastic Monte Carlo variant this pipeline no longer uses (0.0 is passed, giving a deterministic
   // lockstep start): the lockstep moire it was meant to fight only exists under binary hit/miss
   // visibility, while the continuous validation of the current design makes the output a continuous
   // function of the screen position even for a deterministic march, which temporal stability requires.
   const vec3 firstCrossing = ssrHizIntersectCellBoundary(ray, dir, ssrHizCell(ray.xy, startCellCount), startCellCount, crossStep, crossOffset);
   ray = mix(ray, firstCrossing, startJitter);

   float iterations = 0.0;
   while (level >= HIZ_STOP_LEVEL && iterations < HIZ_MAX_ITERATIONS)
   {
      const vec2 cellCount = ssrHizCellCount(level, screenSize);
      const vec2 oldCellId = ssrHizCell(ray.xy, cellCount);
      // Minimum depth plane of the cell the ray is in (sampled at the texel center with point filtering)
      const float minZ = SSR_HIZ_SAMPLE((oldCellId + 0.5) / cellCount, level);

      vec3 tmpRay = ray;
      if (dir.z > 0.0)
      {
         // Ray travelling away from the camera: fast forward to the cell depth plane when in front of it
         const float minMinusRay = minZ - ray.z;
         tmpRay = minMinusRay > 0.0 ? ray + v_z * minMinusRay : tmpRay;
         const vec2 newCellId = ssrHizCell(tmpRay.xy, cellCount);
         if (ssrHizCrossedCellBoundary(oldCellId, newCellId))
         {
            tmpRay = ssrHizIntersectCellBoundary(ray, dir, oldCellId, cellCount, crossStep, crossOffset);
            level = min(maxMipLevel, level + 2.0);
         }
         else if (level == 1.0 && abs(minMinusRay) > 0.0001)
         {
            // Closest cell is empty: the ray can not hit anything here, step over it
            tmpRay = ssrHizIntersectCellBoundary(ray, dir, oldCellId, cellCount, crossStep, crossOffset);
            level = 2.0;
         }
      }
      else if (ray.z < minZ)
      {
         // Ray travelling toward the camera in front of the depth plane: empty cell, step over it
         tmpRay = ssrHizIntersectCellBoundary(ray, dir, oldCellId, cellCount, crossStep, crossOffset);
         level = min(maxMipLevel, level + 2.0);
      }

      ray = tmpRay;
      level -= 1.0;
      iterations += 1.0;

      // Rays leaving the screen are misses (screen edge fade applied by the caller)
      if (any(lessThan(ray.xy, vec2(0.0, 0.0))) || any(greaterThan(ray.xy, vec2(1.0, 1.0))))
         return vec4(ray.xy, ray.z, 0.0);
   }
   const float conf = iterations < float(HIZ_MAX_ITERATIONS) ? 1.0 : 0.0;
   return vec4(ray.xy, ray.z, conf);
}

#endif // SSR_HIZ_COMMON_SH
