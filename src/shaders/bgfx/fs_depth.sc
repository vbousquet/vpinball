// license:GPLv3+

// Fragment shader of the depth prepass:
// - base variant only performs alpha testing/discards, as color writes are masked out
// - OUT_NORMAL variant outputs the view space shaded normal xy (normal mapping applied), with the
//   z component reconstructed by consumers (normal is flipped to always face the viewer)
// - OUT_NORMAL+MOTION additionally outputs the camera motion vector in zw: the screen space UV
//   displacement of the pixel between the previous and the current frame, consumed by the AO
//   temporal accumulation when the camera is dynamic (VR or headtracking)

// Inputs must exactly match the vertex shader outputs (vs_depth & vs_ball)
$input v_worldPos, v_normal, v_texcoord0
#ifdef STEREO
    $input v_eye
#endif
#ifdef CLIP
    $input v_clipDistance
#endif
#ifdef MOTION
    $input v_clipPos, v_prevClipPos
#endif

#include "common.sh"

#if defined(OUT_NORMAL) && defined(TEX)
SAMPLER2D      (tex_base_normalmap, 4); // normal map
#endif
#ifdef OUT_NORMAL
// Per part screen space reflection attributes written to the second color attachment of the prepass:
// x = perceptual roughness, y = reflection strength (consumed by the HiZ SSR pipeline). The roughness
// is the shaded material's, carried by a dedicated uniform since it is applied centrally with the
// material state while the strength is authored per part
uniform vec4 ssrAttributes;
uniform vec4 ssrMaterial;
#endif
#ifdef AT
SAMPLER2D      (tex_base_color, 0); // base color
uniform vec4 alphaTestValue; // FIXME Actually float but extended to vec4 for BGFX (and we could use the builtin)
#endif

#if defined(AT) || (defined(OUT_NORMAL) && defined(TEX))
uniform vec4 u_basic_shade_mode;
#define noMipMaps           (u_basic_shade_mode.w != 0.0)
#endif

#if defined(OUT_NORMAL) && defined(TEX)
#ifdef STEREO
    uniform mat4 matWorldViewInverseTranspose[2];
    #define mWorldViewInverseTranspose matWorldViewInverseTranspose[int(round(v_eye))]
#else
    uniform mat4 matWorldViewInverseTranspose;
    #define mWorldViewInverseTranspose matWorldViewInverseTranspose
#endif

uniform vec4 objectSpaceNormalMap; // float extended to vec4 for BGFX FIXME float uniforms are not supported: group or declare as vec4

#define doNormalMapping     (u_basic_shade_mode.y != 0.0)
#endif

#if !defined(AT) && !defined(CLIP)
EARLY_DEPTH_STENCIL
#endif
void main() {
   #ifdef CLIP
   if (v_clipDistance < 0.0)
      discard;
   #endif

   #ifdef AT
      vec4 pixel;
      if (noMipMaps)
         pixel = texNoLod(tex_base_color, v_texcoord0);
      else
         pixel = texture2D(tex_base_color, v_texcoord0);
      if (pixel.a <= alphaTestValue.x)
         discard; //stop the pixel shader if alpha test should reject pixel
   #endif

   #ifdef OUT_NORMAL
      vec3 N = normalize(v_normal);
      #if defined(TEX)
         BRANCH if (doNormalMapping)
         {
            vec3 tn;
            if (noMipMaps)
               tn = texNoLod(tex_base_normalmap, v_texcoord0).xyz * (255./127.) - (128./127.);
            else
               tn = texture2D(tex_base_normalmap, v_texcoord0).xyz * (255./127.) - (128./127.);

            BRANCH if (objectSpaceNormalMap.x != 0.0)
            { // Object space: this matches the object space, +X +Y +Z, export/baking in Blender with our trafo setup
               N = normalize(mul(mWorldViewInverseTranspose, vec4(tn.x, tn.y, -tn.z, 0.0)).xyz);
            }
            else
            { // Tangent space
               N = normalize(mul(TBN_trafo(N, v_worldPos, v_texcoord0), tn).xyz);
            }
         }
      #endif
      // Flip the normal to always face the viewer so that z can be reconstructed from xy
      if (N.z < 0.0)
         N = -N;
      #ifdef MOTION
         // Screen space UV displacement between the previous and the current frame camera transforms,
         // evaluated per pixel (the interpolated clip positions are divided here)
         vec2 motion = vec2(0.0, 0.0);
         BRANCH if (v_prevClipPos.w > 0.0)
         {
            const vec2 delta = v_clipPos.xy / v_clipPos.w - v_prevClipPos.xy / v_prevClipPos.w;
            #if TEX_V_IS_UP
               motion = 0.5 * delta;
            #else
               motion = vec2(0.5 * delta.x, -0.5 * delta.y);
            #endif
         }
         gl_FragData[0] = vec4(N.xy, motion);
      #else
         gl_FragData[0] = vec4(N.xy, 0.0, 1.0);
      #endif
      gl_FragData[1] = vec4(max(ssrMaterial.x, 0.0), max(ssrAttributes.y, 0.0), ssrMaterial.z, 0.0);
   #else
      gl_FragData[0] = vec4_splat(0.0);
   #endif
}
