// license:GPLv3+

// Full resolution resolve of the temporally accumulated half resolution HiZ SSR: joint bilateral
// upsampling of the accumulated reflection against the depth prepass depth/normals, weighted by
// the surface reflection strength (depth prepass attribute attachment) and a fresnel-like view
// dependent weight, additively composited over the lit scene. The march output is continuous
// everywhere (smooth validation, scene content fallback instead of black misses) so it is
// composited as is; the base shading's baked/environment specular remains underneath.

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

#include "ssr_hiz_common.sh"

void main()
{
   const vec2 u = v_texcoord0;
   const vec3 color0 = texStereoNoLod(tex_fb_filtered, u).rgb;

   const float depth0 = texStereoNoLod(tex_depth, u).x;
   if ((depth0 == 1.0) || (depth0 == 0.0))
   {
      gl_FragColor = vec4(color0, 1.0);
      return;
   }

   const vec4 attrib = texStereoNoLod(tex_ssr_attrib, u);
   const float roughness = attrib.x;
   const float strength = attrib.y;
   if (strength < 0.005)
   {
      gl_FragColor = vec4(color0, 1.0);
      return;
   }

   // Joint bilateral 2x2 upsampling of the half resolution accumulation
   const vec3 N = ssrDecodeNormal(texStereoNoLod(tex_normals, u).xy);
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

   // Fresnel like view dependent weight: reflections are physically weak at normal incidence and
   // strong at grazing angles, and applying the full authored strength uniformly overshoots the
   // reflection energy (typ. the open playfield seen from above). The floor keeps a usable authoring
   // range since the composite is additive instead of energy conserving.
   const vec3 posV = ssrDepthToViewPos(u, depth0 SSR_EYE_ARG);
   const vec3 Vv = -normalize(posV);
   const float cosTheta = saturate(dot(N, Vv));
   const float fresnelW = 0.4 + 0.6 * pow(1.0 - cosTheta, 3.0);

   // The accumulated reflection is composited as is, additively weighted by the surface strength: the
   // continuous visibility of the march (smooth validation, fallback radiance instead of black misses)
   // makes it meaningful everywhere, so there is no hit rate to normalize nor miss to fade. In particular
   // un-premultiplying low confidence samples was tried and only amplified the artifact prone pixels
   // (screen edges, thin geometry) back to full strength.
   gl_FragColor = vec4(color0 + strength * fresnelW * accum.rgb, 1.0);
}
