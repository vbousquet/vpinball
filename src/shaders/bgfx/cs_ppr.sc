// license:GPLv3+

// Pixel-projected reflections (PPR, after Cichocki's "Optimized Pixel-Projected Reflections for
// Planar Reflectors") for the 4 exact planar reflectors of a pinball table: the playfield plane
// and the 3 side walls (left/right/far end) rising from the playfield to the glass. Instead of ray
// marching, the scene pixels of the depth prepass are mirrored across each reflector plane and
// scattered into the screen space of the main view: at the screen position where a mirrored pixel
// lands, it is exactly the reflected content a reflector surface at that pixel would show. Competing
// pixels are resolved by a z test (atomic min on the projected depth), holes are dilated, and the
// reflection gather in the HiZ SSR trace pass reads the winning source pixel of the entry table.
//
// The entry tables pack the 4 planes x eyes in a non array texture (portability of atomics, which
// image arrays do not guarantee across backends): plane regions in a 2x2 grid, eyes stacked vertically.
//   region(plane, eye) origin = ((plane & 1) * regionW, (plane >> 1) * regionH + eye * 2 * regionH)
//
// Variants:
// - CLEAR: reset the depth competition table (and the payload table) before scattering
// - SCATTER1: project mirrored pixels, atomic min competition on the projected depth
// - SCATTER2: project again, write the source pixel payload where the competition was won
// - FILL: dilate the payload into small holes (magnification of the mirror warp leaves 1-2px holes)
//
// u_pprRegion = xy: region size (full resolution: the entry tables and the scatter grid share the depth prepass resolution), zw: full resolution size (depth prepass)
// u_pprGeom = xy: table width/height (world units), z: plane self exclusion distance, w: eye count

#include "bgfx_compute.sh"

#if BGFX_SHADER_LANGUAGE_GLSL || BGFX_SHADER_LANGUAGE_ESSL
   #define ATOMIC_MIN_IMAGE(img, pos, val) imageAtomicMin(img, pos, val)
   #define LOADPIXEL_r32ui(img, pos) imageLoad(img, pos).x
   #define STOREPIXEL_r32ui(img, pos, val) imageStore(img, pos, uvec4(val, 0u, 0u, 0u))
#else
   #define ATOMIC_MIN_IMAGE(img, pos, val) InterlockedMin(img[pos], val)
   #define LOADPIXEL_r32ui(img, pos) img[pos].x
   #define STOREPIXEL_r32ui(img, pos, val) img[pos] = uint4(val, 0u, 0u, 0u)
#endif

UIMAGE2D_RW(u_pprDepth, r32ui, 0);    // Depth competition table (z' bits, atomic min)
IMAGE2D_RW(u_pprPayloadIn, rg32f, 1);  // Payload table, input of the fill pass / output of the scatter
IMAGE2D_WO(u_pprPayloadOut, rg32f, 2); // Payload table, output of the fill pass

uniform vec4 u_pprRegion; // xy = region size, zw = full resolution size
uniform vec4 u_pprGeom;   // xy = table width/height, z = plane self exclusion distance, w = eye count
uniform vec4 u_pprSkip;   // x = bitmask of the planes covered by a reflection probe (their entries are not computed)
uniform mat4 u_matView[2];
uniform mat4 u_matViewInv[2];
uniform mat4 u_matProj[2];
uniform mat4 u_matProjInv[2];

#ifdef ARRAY
   SAMPLER2DARRAY(u_DepthSampler, 3);
   #define DEPTH_FETCH(px, eye) texelFetch(u_DepthSampler, ivec3(px, eye), 0).x
#else
   SAMPLER2D(u_DepthSampler, 3);
   #define DEPTH_FETCH(px, eye) texelFetch(u_DepthSampler, px, 0).x
#endif

#if defined(TARGET_glsl) || defined(TARGET_essl)
   #define TEX_V_IS_UP 1
#else
   #define TEX_V_IS_UP 0
#endif

// View space reconstruction/projection, same conventions as ssr_hiz_common.sh (flipped projection,
// uv with y down as in the textures, depth buffer z)
vec3 pprDepthToViewPos(const vec2 u, const float d, const int eye)
{
   #if TEX_V_IS_UP
      const vec4 clip = vec4(u.x * 2.0 - 1.0, u.y * 2.0 - 1.0, d * 2.0 - 1.0, 1.0);
   #else
      const vec4 clip = vec4(u.x * 2.0 - 1.0, 1.0 - u.y * 2.0, d, 1.0);
   #endif
   const vec4 p = mul(u_matProjInv[eye], clip);
   return p.xyz / p.w;
}

vec3 pprViewToUvZ(const vec3 pos, const int eye)
{
   const vec4 clip = mul(u_matProj[eye], vec4(pos, 1.0));
   const vec3 ndc = clip.xyz / clip.w;
   #if TEX_V_IS_UP
      return vec3(ndc.x * 0.5 + 0.5, ndc.y * 0.5 + 0.5, ndc.z * 0.5 + 0.5);
   #else
      return vec3(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5, ndc.z);
   #endif
}

// Mirror a world position across one of the 4 reflector planes (axis aligned in table/world space):
// 0 = playfield (z = 0), 1 = left wall (x = 0), 2 = right wall (x = tableW), 3 = far wall (y = 0)
vec3 pprMirror(const vec3 p, const int plane)
{
   if (plane == 0)
      return vec3(p.x, p.y, -p.z);
   else if (plane == 1)
      return vec3(-p.x, p.y, p.z);
   else if (plane == 2)
      return vec3(2.0 * u_pprGeom.x - p.x, p.y, p.z);
   else
      return vec3(p.x, -p.y, p.z);
}

// Signed distance of a world position to the reflector plane, positive on the interior side (the side
// the camera looks at): the mirror reflection only makes sense for interior content, exterior pixels
// (behind the walls, under the playfield) must not scatter. Also used to exclude the reflector surface
// itself from its own scattering (its mirror image is itself and would degenerately win every competition)
float pprPlaneDist(const vec3 p, const int plane)
{
   if (plane == 0)
      return p.z;
   else if (plane == 1)
      return p.x;
   else if (plane == 2)
      return u_pprGeom.x - p.x;
   else
      return p.y;
}

// Project the mirrored image of the source pixel for the given plane/eye. Returns the unfloored
// projection inside the region in xy (pixel units) and the depth competition key in w (0 on rejection):
// the caller derives the target pixel by flooring and the fractional source position of the payload
// (the unfloored position is what the exactness of the gather reconstruction relies on)
vec4 pprScatterTarget(const vec3 posW, const int plane, const int eye)
{
   const vec2 regionSize = u_pprRegion.xy;
   if (pprPlaneDist(posW, plane) < u_pprGeom.z) // Reflector surface itself / exterior: degenerate mirror
      return vec4(0.0, 0.0, 0.0, 0.0);
   const vec3 mirW = pprMirror(posW, plane);
   const vec3 mirV = mul(u_matView[eye], vec4(mirW, 1.0)).xyz;
   const vec3 uvz = pprViewToUvZ(mirV, eye);
   if ((uvz.x < 0.0) || (uvz.x >= 1.0) || (uvz.y < 0.0) || (uvz.y >= 1.0) || (uvz.z <= 0.0) || (uvz.z >= 1.0))
      return vec4(0.0, 0.0, 0.0, 0.0);
   return vec4(uvz.xy * regionSize, 0.0, uvz.z);
}

NUM_THREADS(8, 8, 1)
void main() {
#if defined(CLEAR)
   const ivec2 pos = ivec2(gl_GlobalInvocationID.xy);
   const ivec2 size = ivec2(u_pprRegion.xy) * ivec2(2, 2 * int(u_pprGeom.w));
   if (any(greaterThanEqual(pos, size)))
      return;
   STOREPIXEL_r32ui(u_pprDepth, pos, 0xFFFFFFFFu);
   imageStore(u_pprPayloadIn, pos, vec4(0.0, 0.0, 0.0, 0.0));

#elif defined(SCATTER1) || defined(SCATTER2)
   // The z dispatch slice is the eye index only: the 4 reflector planes are looped inside the shader,
   // sharing the depth fetch and the view/world space reconstruction (and avoiding z heavy dispatches,
   // less efficient/portable). Each plane competition remains independent thanks to the packed regions.
   const ivec2 srcPixel = ivec2(gl_GlobalInvocationID.xy);
   const int eye = int(gl_GlobalInvocationID.z);
   if (any(greaterThanEqual(srcPixel, ivec2(u_pprRegion.xy))))
      return;
   const ivec2 fullPx = srcPixel; // The scatter grid is the full resolution depth prepass itself
   const vec2 uv = (vec2(fullPx) + 0.5) / u_pprRegion.zw; // uv matching the sampled depth texel
   const float depth = DEPTH_FETCH(fullPx, eye);
   if ((depth == 1.0) || (depth == 0.0)) // Sky or ancillary window: no positional content to mirror
      return;
   const vec3 posV = pprDepthToViewPos(uv, depth, eye);
   const vec3 posW = mul(u_matViewInv[eye], vec4(posV, 1.0)).xyz;
   const vec2 regionSize = u_pprRegion.xy;
   const int skipMask = int(u_pprSkip.x + 0.5);
   for (int plane = 0; plane < 4; plane++)
   {
      if ((skipMask & (1 << plane)) != 0) // Plane covered by a reflection probe: the probe is its provider, no entries needed
         continue;
      const vec4 proj = pprScatterTarget(posW, plane, eye);
      if (proj.w == 0.0)
         continue;
      const ivec2 regionOrigin = ivec2((plane & 1) * int(regionSize.x), (plane >> 1) * int(regionSize.y) + eye * 2 * int(regionSize.y));
      const ivec2 tp = regionOrigin + ivec2(proj.xy);
#if defined(SCATTER1)
      ATOMIC_MIN_IMAGE(u_pprDepth, tp, floatBitsToUint(proj.w));
#else
      // Write the payload where this pixel won the competition: exact bit equality, the projection
      // being the same deterministic computation in both passes. Two winners with the exact same depth
      // both write (benign last writer wins). The payload is the fractional source position correcting
      // the pixel center snap of the scatter: the projection lands at proj.xy while the target pixel
      // center is floor(proj) + 0.5, so the position the gather must sample is the source pixel center
      // plus the overshoot (unit Jacobian first order correction: srcPixel + 1 - frac(proj)). Positions
      // are strictly positive, 0 marks the empty payload
      if (LOADPIXEL_r32ui(u_pprDepth, tp) == floatBitsToUint(proj.w))
      {
         const vec2 corrected = vec2(srcPixel) + vec2(1.0, 1.0) - fract(proj.xy);
         imageStore(u_pprPayloadIn, tp, vec4(corrected, 0.0, 0.0));
      }
#endif
   }

#elif defined(FILL)
   // Dilate valid payloads into holes: for an empty pixel, copy the payload of a valid neighbor inside
   // a 7x7 window clamped to its plane/eye region. The mirror warp magnification is anisotropic and
   // unbounded at grazing reflection angles, so holes reach several pixels along the walls and lanes.
   // The copy is depth aware: holes form inside the magnified foreground surface, so the neighbor
   // winning the closest depth competition in the window is the right continuation, while a purely
   // distance based copy leaks background content into the foreground holes near occlusion boundaries
   // (typ. the plastics arching over the lane woods). Dilated payloads are written negated: the gather
   // uses the magnitude and the sign marks the fill provenance for the debug visualization. Valid
   // pixels copy through. Larger empty areas stay empty and fall back to the HiZ march in the gather.
   const ivec2 pos = ivec2(gl_GlobalInvocationID.xy);
   const ivec2 regionSize = ivec2(u_pprRegion.xy);
   const int nEyes = int(u_pprGeom.w);
   const ivec2 size = regionSize * ivec2(2, 2 * nEyes);
   if (any(greaterThanEqual(pos, size)))
      return;
   // Planes covered by a reflection probe are not computed at all: the probe is their reflection provider
   const int fillPlane = (pos.x / regionSize.x) + 2 * ((pos.y / regionSize.y) % 2);
   if ((int(u_pprSkip.x + 0.5) & (1 << fillPlane)) != 0)
      return;
   const vec2 center = imageLoad(u_pprPayloadIn, pos).xy;
   if (center.x != 0.0)
   {
      imageStore(u_pprPayloadOut, pos, vec4(center, 0.0, 0.0));
      return;
   }
   // Region bounds for this pixel (the dilation must not bleed across planes/eyes)
   const ivec2 regionOrigin = ivec2((pos.x / regionSize.x) * regionSize.x, (pos.y / regionSize.y) * regionSize.y);
   const ivec2 rmin = regionOrigin;
   const ivec2 rmax = regionOrigin + regionSize - 1;
   vec2 best = vec2(0.0, 0.0);
   uint bestKey = 0xFFFFFFFFu;
   int bestDist = 2147483647;
   // Radius back to 2: the full resolution scatter quarters the hole sizes, so the fill returns to
   // its small gap cleanup role and the longer copies that ghosted the thin reflected content recede
   for (int dy = -2; dy <= 2; dy++)
      for (int dx = -2; dx <= 2; dx++)
      {
         const ivec2 np = clamp(pos + ivec2(dx, dy), rmin, rmax);
         const vec2 v = imageLoad(u_pprPayloadIn, np).xy;
         if (v.x == 0.0)
            continue;
         // The competition key is the winner depth bits (atomic min): smaller is closer to the camera,
         // the foreground layer the holes belong to. Spatial distance only breaks depth ties
         const uint key = LOADPIXEL_r32ui(u_pprDepth, np);
         const int dist = abs(dx) + abs(dy);
         if ((key < bestKey) || ((key == bestKey) && (dist < bestDist)))
         {
            best = v;
            bestKey = key;
            bestDist = dist;
         }
      }
   imageStore(u_pprPayloadOut, pos, vec4(-best.x, best.y, 0.0, 0.0));
#endif
}
