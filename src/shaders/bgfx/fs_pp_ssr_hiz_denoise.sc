// license:GPLv3+

// Spatial filter of the deterministic HiZ SSR march: roughness aware bilateral filtering of the
// reflection radiance before temporal accumulation. The point is not Monte Carlo noise (there is
// none) but the aliasing of the mirror direction field and hit visibility at pixel frequency, which
// is worst exactly on sharp near mirror surfaces: this high frequency content is unrepresentable in
// half resolution screen space, so blurring it away is strictly better than displaying it aliased
// (the stable moire). The bilateral depth/normal weights protect geometric edges. Runs at half
// resolution.

#ifdef STEREO
$input v_texcoord0, v_eye
#else
$input v_texcoord0
#endif

#include "common.sh"

uniform vec4 w_h_height; // xy = inverse half resolution size, zw = inverse full resolution size

SAMPLER2DSTEREO(tex_fb_unfiltered, 0);  // Raw march radiance
SAMPLER2DSTEREO(tex_depth,         4);  // Depth prepass depth attachment
SAMPLER2DSTEREO(tex_normals,       6);  // Depth prepass color attachment: xy = shaded normal
SAMPLER2DSTEREO(tex_ssr_attrib,   11);  // Depth prepass attribute attachment: x = roughness, y = strength
SAMPLER2DSTEREO(tex_ssr_hiz,     12); // HiZ pyramid (only referenced by the unused marcher in the shared header)
SAMPLER2DSTEREO(tex_ssr_sideband, 8); // Specular sideband of the main shading pass (per pixel roughness of the PBR parts)

#include "ssr_hiz_common.sh"

void main()
{
   const vec2 u = v_texcoord0;
   const vec4 center = texStereoNoLod(tex_fb_unfiltered, u);
   if (center.a <= 0.0)
   {
      gl_FragColor = center;
      return;
   }

   const float depth0 = texStereoNoLod(tex_depth, u).x;
   vec3 N0 = ssrDecodeNormal(texStereoNoLod(tex_normals, u).xy);
   // PBR shaded parts (prepass attribute z): per pixel roughness of the specular sideband, the prepass attribute only carrying the material uniform
   const vec4 attrib = texStereoNoLod(tex_ssr_attrib, u);
   const float roughness = attrib.z > 0.5 ? max(texStereoNoLod(tex_ssr_sideband, u).a, 0.045) : attrib.x;
   // Orient the sign ambiguous normal toward the viewer before deriving the surface curvature (see the
   // trace pass): the encoding flip negates the whole normal, which would read as a spurious curvature
   // spike along the z sign boundary
   const vec3 posV = ssrDepthToViewPos(u, depth0 SSR_EYE_ARG);
   if (dot(N0, posV) > 0.0) // dot with -V without the normalization (V = -posV normalized)
      N0 = -N0;
   const vec3 dNx = dFdx(N0);
   const vec3 dNy = dFdy(N0);
   const float curvature = sqrt(dot(dNx, dNx) + dot(dNy, dNy));

   // 5x5 bilateral reuse. The spread grows with roughness but stays significant even for mirror sharp
   // lobes: sharp reflections alias the mirror direction field and the hit visibility at pixel frequency
   // (the stable moire), and only spatial spreading blurs this aliased energy away, the true high frequency
   // content being unrepresentable in half resolution screen space anyway. Curved surfaces widen the
   // spread since their content and hit visibility are incoherent by construction (see the trace pass)
   const float spread = 1.4 + roughness * 1.5 + curvature * 10.0; // in half res texels
   vec4 sum = vec4(0.0, 0.0, 0.0, 0.0);
   float weightSum = 0.0;
   UNROLL for (int dy = -2; dy <= 2; dy++)
      UNROLL for (int dx = -2; dx <= 2; dx++)
      {
         const vec2 o = vec2(float(dx), float(dy));
         const float dist2 = dot(o, o);
         if (dist2 > 4.0)
            continue;
         const vec2 sampleUV = u + o * w_h_height.xy;
         const vec4 sample_ = texStereoNoLod(tex_fb_unfiltered, sampleUV);
         // Skip empty samples: they carry no information and would dim the result (the premultiplied
         // form already encodes the hit probability in its alpha, reusing only hits is the point)
         if (sample_.a <= 0.0)
            continue;
         // Bilateral geometric similarity weights against the center receiver surface
         const float sampleDepth = texStereoNoLod(tex_depth, sampleUV).x;
         const float depthW = 1.0 / (1.0 + abs(sampleDepth - depth0) * 500.0);
         const vec3 sampleN = ssrDecodeNormal(texStereoNoLod(tex_normals, sampleUV).xy);
         const float normalW = pow(abs(dot(sampleN, N0)), 8.0); // sign agnostic: stored normals are z-positive-flipped, see trace pass
         // Gaussian spatial weight, wider for rough surfaces
         const float spatialW = exp2(-dist2 / (spread * spread));
         const float weight = spatialW * depthW * normalW;
         sum += sample_ * weight;
         weightSum += weight;
      }

   gl_FragColor = weightSum > 0.0001 ? sum / weightSum : center;
}
