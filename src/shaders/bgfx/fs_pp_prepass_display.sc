// license:GPLv3+

// Debug views of the depth prepass buffers, used by the renderer inspection:
// - DEPTH: the prepass depth attachment (near = white, far/cleared = black)
// - NORMAL: shaded view space normals from attachment 0 (xy, z reconstructed, viewer facing)
// - MOTION: camera/object motion vectors from attachment 0 (zw, UV displacement, centered on 0.5)

#ifdef STEREO
$input v_texcoord0, v_eye
#else
$input v_texcoord0
#endif

#include "common.sh"

#if defined(DEPTH)
SAMPLER2DSTEREO(tex_depth, 4); // Depth prepass depth attachment
#elif defined(NORMAL)
SAMPLER2DSTEREO(tex_normals, 6); // Prepass attachment 0: xy = shaded normal, zw = motion vectors
SAMPLER2DSTEREO(tex_depth, 4); // Depth prepass depth attachment (for the viewer orientation below)
#ifdef STEREO
   uniform mat4 matProjInv[2];
   #define mProjInv matProjInv[int(round(v_eye))]
   #define DSP_EYE_PARAM , const float v_eye
   #define DSP_EYE_ARG , v_eye
#else
   uniform mat4 matProjInv;
   #define mProjInv matProjInv
   #define DSP_EYE_PARAM
   #define DSP_EYE_ARG
#endif
#elif defined(MOTION)
SAMPLER2DSTEREO(tex_normals, 6); // Prepass attachment 0: xy = shaded normal, zw = motion vectors
#endif

#if defined(NORMAL)
// View space reconstruction from the prepass depth, same conventions as ssr_hiz_common
vec3 dspDepthToViewPos(const vec2 u, const float d DSP_EYE_PARAM)
{
   #if TEX_V_IS_UP
      const vec4 clip = vec4(u.x * 2.0 - 1.0, u.y * 2.0 - 1.0, d * 2.0 - 1.0, 1.0);
   #else
      const vec4 clip = vec4(u.x * 2.0 - 1.0, 1.0 - u.y * 2.0, d, 1.0);
   #endif
   const vec4 p = mul(mProjInv, clip);
   return p.xyz / p.w;
}
#endif

void main()
{
#if defined(DEPTH)
   const float d = texStereoNoLod(tex_depth, v_texcoord0).x;
   gl_FragColor = vec4(FBGamma(saturate(vec3_splat(1.0 - d))), 1.0);
#elif defined(NORMAL)
   const vec2 n = texStereoNoLod(tex_normals, v_texcoord0).xy;
   vec3 N = vec3(n, sqrt(saturate(1.0 - dot(n, n))));
   const float depth0 = texStereoNoLod(tex_depth, v_texcoord0).x;
   const vec3 posV = dspDepthToViewPos(v_texcoord0, depth0 DSP_EYE_ARG);
   if (dot(N, -posV) < 0.0) // orient toward the viewer (dot with non normalized V is enough)
      N = -N;
   gl_FragColor = vec4(FBGamma(saturate(N * 0.5 + 0.5)), 1.0);
#else // MOTION
   const vec2 mv = texStereoNoLod(tex_normals, v_texcoord0).zw;
   gl_FragColor = vec4(FBGamma(saturate(vec3(mv * 20.0 + 0.5, 0.5))), 1.0);
#endif
}
