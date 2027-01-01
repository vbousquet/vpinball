// license:GPLv3+

// Full resolution resolve of the HiZ SSR: the pixels covered by the pixel-projected planar reflectors
// are gathered here exactly, at full resolution and free of any filtering (the exact content is noise
// free by construction, so the half resolution representation, the denoise spreading and the temporal
// accumulation of the march chain would only degrade it), the other pixels upsampling the temporally
// accumulated half resolution march with a joint bilateral filter.
//
// The chained radiance is composited per pixel according to the shading family:
// - PBR shaded parts (prepass attribute z): the resolve owns their indirect specular lobe, applying the
//   split sum weighting written by the shading pass to the specular sideband (colored DFG x F0 weight,
//   occlusion included) to the chained radiance. This is the standard PBR indirect specular evaluation,
//   the chain being the radiance source of the same lobe the environment map otherwise feeds (and its
//   final fallback inside the chain), so the composition is a source replacement, not an addition.
// - Legacy parts: the additive strength x fresnel weighting of the original pipeline, over the base
//   shading's baked/environment specular which remains underneath.

#ifdef STEREO
$input v_texcoord0, v_eye
#else
$input v_texcoord0
#endif

#include "common.sh"

uniform vec4 w_h_height; // xy = inverse half resolution size, zw = inverse full resolution size

SAMPLER2DSTEREO(tex_fb_filtered, 0);  // Lit scene color (input framebuffer)
SAMPLER2DSTEREO(tex_depth,       4);  // Depth prepass depth attachment
SAMPLER2DSTEREO(tex_normals,     6);  // Depth prepass color attachment: xy = shaded normal, zw = motion vector
SAMPLER2DSTEREO(tex_ssr_attrib,  11); // Depth prepass attribute attachment: x = roughness, y = reflection strength
SAMPLER2DSTEREO(tex_ssr_accum,   14); // Half resolution accumulated reflection
SAMPLER2DSTEREO(tex_ssr_hiz,     12); // HiZ pyramid (only referenced by the unused marcher in the shared header)
SAMPLER2DSTEREO(tex_ssr_color,   13); // Roughness prefiltered lit scene color pyramid
SAMPLER2D(tex_ssr_ppr,           15); // Pixel-projected reflection payload tables (4 planes x eyes, packed in a 2d grid)
SAMPLER2DSTEREO(tex_ssr_probe,     10); // Reflection probe mip chains (primary content of their projection plane reflections)
SAMPLER2DSTEREO(tex_ssr_probe1,    2);
SAMPLER2DSTEREO(tex_ssr_probe2,    3);
SAMPLER2DSTEREO(tex_ssr_probe3,    5);
SAMPLER2DSTEREO(tex_ssr_sideband, 8); // Specular sideband of the main shading pass: rgb = split sum indirect specular weight (DFG x F0 with occlusion), a = per pixel roughness (PBR parts only)

uniform vec4 u_ssrHizParams; // w = HiZ mip count - 1
uniform vec4 u_ssrHizScreen; // xy = full resolution size, zw = half resolution size
uniform vec4 u_ssrProbeParams; // x = active probe count, y = reflection sources debug visualization flag
uniform vec4 u_ssrProbePlanes[4]; // world space reflection plane of the probes (xyz = normal, w = plane offset: dot(n, x) + w = 0)
uniform vec4 u_pprParams; // x = table width, y = table height, z = plane distance tolerance, w = glass height
#ifdef STEREO
   uniform mat4 u_pprMatViewInv[2];
   #define mPprViewInv u_pprMatViewInv[int(round(v_eye))]
#else
   uniform mat4 u_pprMatViewInv;
   #define mPprViewInv u_pprMatViewInv
#endif

#include "ssr_hiz_common.sh"

// Identify the exact planar reflector a pixel's surface belongs to, if any (same test as the trace pass)
int pprReflectorPlane(const vec3 posW, const vec3 normalW)
{
   const float tableW = u_pprParams.x;
   const float tableH = u_pprParams.y;
   const float distTol = u_pprParams.z;
   const float glassH = u_pprParams.w;
   const float cosTol = 0.9; // The planar mirror is exact only for surfaces parallel to the plane
   if ((normalW.z > cosTol) && (abs(posW.z) < distTol) && (posW.x >= 0.0) && (posW.x <= tableW) && (posW.y >= 0.0) && (posW.y <= tableH))
      return 0;
   if ((normalW.x > cosTol) && (abs(posW.x) < distTol) && (posW.y >= 0.0) && (posW.y <= tableH) && (posW.z >= 0.0) && (posW.z <= glassH))
      return 1;
   if ((normalW.x < -cosTol) && (abs(posW.x - tableW) < distTol) && (posW.y >= 0.0) && (posW.y <= tableH) && (posW.z >= 0.0) && (posW.z <= glassH))
      return 2;
   if ((normalW.y > cosTol) && (abs(posW.y) < distTol) && (posW.x >= 0.0) && (posW.x <= tableW) && (posW.z >= 0.0) && (posW.z <= glassH))
      return 3;
   return -1;
}

void main()
{
   const vec2 u = v_texcoord0;
   const vec3 color0 = texStereoNoLod(tex_fb_filtered, u).rgb;

   const bool debugMode = u_ssrProbeParams.y > 0.5;
   const float depth0 = texStereoNoLod(tex_depth, u).x;
   if ((depth0 == 1.0) || (depth0 == 0.0))
   {
      // Debug: black = sky or no depth (the visualization is the pure reflection source, unmixed)
      gl_FragColor = debugMode ? vec4(0.0, 0.0, 0.0, 1.0) : vec4(color0, 1.0);
      return;
   }

   const vec4 attrib = texStereoNoLod(tex_ssr_attrib, u);
   const float strength = attrib.y;
   // PBR shaded parts (prepass attribute z): the indirect specular lobe is fully owned by this resolve,
   // weighted by the split sum weighting written by the shading pass to the specular sideband (colored for
   // metals, occlusion included), the environment specular having been deferred there instead of shaded in
   // the base pass. Legacy parts keep the additive strength x fresnel weighting of the original pipeline
   const bool isPbr = attrib.z > 0.5;
   if (!isPbr && (strength < 0.005) && !debugMode)
   {
      gl_FragColor = vec4(color0, 1.0);
      return;
   }
   const vec4 sideband = isPbr ? texStereoNoLod(tex_ssr_sideband, u) : vec4_splat(0.0);
   const float roughness = isPbr ? max(sideband.a, 0.045) : attrib.x;

   // The stored normals are sign ambiguous (flipped to positive z, see the trace pass): orient toward
   // the viewer, which the fresnel weight requires (an away pointing normal saturated to a null
   // cosTheta, weighing the reflection at the grazing maximum whatever the true incidence)
   const vec3 posV = ssrDepthToViewPos(u, depth0 SSR_EYE_ARG);
   const vec3 Vv = -normalize(posV);
   vec3 N = ssrDecodeNormal(texStereoNoLod(tex_normals, u).xy);
   if (dot(N, Vv) < 0.0)
      N = -N;
   const float cosTheta = saturate(dot(N, Vv));
   const float fresnelW = 0.4 + 0.6 * pow(1.0 - cosTheta, 3.0);
   const vec3 reflW = isPbr ? sideband.rgb : vec3_splat(strength * fresnelW);
   if (isPbr && (reflW.r + reflW.g + reflW.b < 0.005) && !debugMode)
   {
      gl_FragColor = vec4(color0, 1.0);
      return;
   }

   // Exact planar reflections, gathered here at full resolution: the payload table entry at this pixel
   // holds the mirrored source pixel winning the depth competition, dilation filled into small holes
   // (negated, the sign only marking the fill provenance for the trace pass debug visualization). The
   // lobe footprint mip selection is the same roughness aware cone tracing integration as the march
   // path, minus the curvature widening: the exact gather is a warp lookup, not a reflection direction
   // field, so receiver curvature does not alias it. Skipped in debug mode, the reflection sources
   // visualization flowing through the accumulated chain instead
   const int pprPlane = (u_ssrProbeParams.y < 0.5) ? pprReflectorPlane(mul(mPprViewInv, vec4(posV, 1.0)).xyz, mul(mPprViewInv, vec4(N, 0.0)).xyz) : -1;

   // Exact planar reflections of the reflection probes: receivers on the projection plane of a probe are
   // mirrored by its render (the mirrored camera shares the receiver view projection, so the reflected content
   // projects to the receiver's own screen position), covering off screen content the pixel-projected tables
   // can not. The probes are the primary providers of their planes: they are gathered here exactly, at full
   // resolution, the pixel-projected entries of a plane applying only when no probe covers it
   const vec3 probePosW = mul(mPprViewInv, vec4(posV, 1.0)).xyz;
   const vec3 probeNormalW = mul(mPprViewInv, vec4(N, 0.0)).xyz;
   const int nProbes = debugMode ? 0 : int(u_ssrProbeParams.x + 0.5);
   int probeIdx = -1;
   UNROLL for (int probeI = 0; probeI < 4; probeI++)
   {
      if ((probeI < nProbes) && (probeIdx < 0))
      {
         const vec4 pl = u_ssrProbePlanes[probeI];
         if ((dot(pl.xyz, probeNormalW) > 0.9) && (abs(dot(pl.xyz, probePosW) + pl.w) < u_pprParams.z))
            probeIdx = probeI;
      }
   }
   if (probeIdx >= 0)
   {
      const float clampedRoughness = max(roughness, 0.12);
      const float aperture = 2.0 * clampedRoughness * clampedRoughness;
      const float projScale = 0.5 * u_ssrHizScreen.y * mProj[1][1];
      const float footprint = max(aperture * projScale, 1.0);
      const float probeLod = clamp(log2(footprint), 0.0, u_ssrHizParams.w);
      vec3 probeRad;
      if (probeIdx == 0)
         probeRad = texStereoLod(tex_ssr_probe, u, probeLod).rgb;
      else if (probeIdx == 1)
         probeRad = texStereoLod(tex_ssr_probe1, u, probeLod).rgb;
      else if (probeIdx == 2)
         probeRad = texStereoLod(tex_ssr_probe2, u, probeLod).rgb;
      else
         probeRad = texStereoLod(tex_ssr_probe3, u, probeLod).rgb;
      gl_FragColor = vec4(color0 + reflW * probeRad, 1.0);
      return;
   }
   if (pprPlane >= 0)
   {
      const vec2 regionSize = u_ssrHizScreen.xy; // The entry tables are full resolution
      const int eye = int(round(v_eye));
      const ivec2 pixel = ivec2(u * regionSize);
      const ivec2 regionOrigin = ivec2((pprPlane & 1) * int(regionSize.x), (pprPlane >> 1) * int(regionSize.y) + eye * 2 * int(regionSize.y));
      const vec2 packedSize = vec2(2.0 * regionSize.x, 2.0 * regionSize.y * N_EYES);
      const vec2 pprUv = (vec2(regionOrigin + pixel) + vec2(0.5, 0.5)) / packedSize;
      // Fractional source position in pixel units, correcting the pixel center snap of the scatter:
      // the gather samples exactly where the mirror warp projects, bilinearly reconstructed by the
      // trilinear color pyramid (x negated for dilation filled entries, the sign marking the provenance)
      const vec2 payload = texNoLod(tex_ssr_ppr, pprUv).xy;
      if (payload.x != 0.0)
      {
         const vec2 srcUv = vec2(abs(payload.x), payload.y) / u_ssrHizScreen.xy;
         const float clampedRoughness = max(roughness, 0.12);
         const float aperture = 2.0 * clampedRoughness * clampedRoughness;
         const float projScale = 0.5 * u_ssrHizScreen.y * mProj[1][1];
         const float footprint = max(aperture * projScale, 1.0);
         const float colorLod = clamp(log2(footprint), 0.0, u_ssrHizParams.w);
         const vec3 exactRad = texStereoLod(tex_ssr_color, srcUv, colorLod).rgb;
         gl_FragColor = vec4(color0 + reflW * exactRad, 1.0);
         return;
      }
   }

   // Joint bilateral 2x2 upsampling of the half resolution accumulation
   const vec2 halfUV = u;
   const vec2 texel = halfUV / w_h_height.xy - 0.5; // position in half res texels
   const vec2 baseTexel = floor(texel);
   const vec2 f = texel - baseTexel;
   vec4 accum = vec4(0.0, 0.0, 0.0, 0.0);
   float totalW = 0.0;
   UNROLL for (int dy = 0; dy <= 1; dy++)
      UNROLL for (int dx = 0; dx <= 1; dx++)
      {
         const vec2 sampleTexel = baseTexel + vec2(float(dx), float(dy));
         const vec2 sampleUV = (sampleTexel + 0.5) * w_h_height.xy;
         const float bilinearW = (dx == 0 ? 1.0 - f.x : f.x) * (dy == 0 ? 1.0 - f.y : f.y);
         // Depth/normal similarity weights against the full resolution receiver
         const float sampleDepth = texStereoNoLod(tex_depth, sampleUV).x;
         const float depthW = 1.0 / (1.0 + abs(sampleDepth - depth0) * 500.0);
         const vec3 sampleN = ssrDecodeNormal(texStereoNoLod(tex_normals, sampleUV).xy);
         const float normalW = pow(abs(dot(sampleN, N)), 8.0); // sign agnostic: stored normals are z-positive-flipped, see trace pass
         const float weight = bilinearW * depthW * normalW;
         accum += texStereoNoLod(tex_ssr_accum, sampleUV) * weight;
         totalW += weight;
      }
   if (totalW > 0.0001)
      accum /= totalW;

   // The accumulated reflection is composited as is, weighted by the surface strength and the fresnel
   // like view dependent weight computed above: reflections are physically weak at normal incidence and
   // strong at grazing angles, and applying the full authored strength uniformly overshoots the
   // reflection energy (typ. the open playfield seen from above). The floor keeps a usable authoring
   // range since the composite is additive instead of energy conserving., additively weighted by the surface strength: the
   // continuous visibility of the march (smooth validation, fallback radiance instead of black misses)
   // makes it meaningful everywhere, so there is no hit rate to normalize nor miss to fade. In particular
   // un-premultiplying low confidence samples was tried and only amplified the artifact prone pixels
   // (screen edges, thin geometry) back to full strength.
   // Debug: the visualization is the pure reflection source color, neither mixed with the rendered
   // scene nor weighted by the surface reflectance (which would dim the sources away exactly where
   // the reflection is weak and the diagnostic most needed)
   gl_FragColor = debugMode ? vec4(accum.rgb, 1.0) : vec4(color0 + reflW * accum.rgb, 1.0);
}
