// license:GPLv3+

$input v_texcoord0
#ifdef STEREO
   $input v_eye
#endif

#include "common.sh"

SAMPLER2D(tex_bake_atlas, 1);
uniform vec4 u_bakeParams;

#ifndef BAKE_UV
   #ifndef BAKE_AO
      #define BAKE_APPLY 1
   #endif
#endif

void main()
{
   const float ao = texture2D(tex_bake_atlas, v_texcoord0).r;
#ifdef BAKE_UV
   gl_FragColor = vec4(texture2D(tex_bake_atlas, v_texcoord0).rgb, 1.0);
#elif defined(BAKE_AO)
   gl_FragColor = vec4(vec3(ao, ao, ao), 1.0);
#else
   // bake_apply is composited with SRCBLEND.ZERO / DESTBLEND.SRC_COLOR, multiplying
   // the framebuffer by the strength-adjusted visibility. Source alpha is one so the
   // same factor preserves any destination alpha.
   const float visibility = saturate(mix(1.0, ao, max(u_bakeParams.x, 0.0)));
   gl_FragColor = vec4(vec3(visibility, visibility, visibility), 1.0);
#endif
}
