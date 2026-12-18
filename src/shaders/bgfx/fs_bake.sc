// license:GPLv3+

$input v_texcoord0, v_worldPos
#ifdef STEREO
   $input v_eye
#endif

#include "common.sh"

SAMPLER2D(tex_bake_atlas, 1);
uniform mat4 matWorld;


void main()
{
   const vec4 bakeData = texture2D(tex_bake_atlas, v_texcoord0);
#ifdef BAKE_UV
   gl_FragColor = vec4(bakeData.rgb, 1.0);
#elif defined(BAKE_AO)
   gl_FragColor = vec4(vec3_splat(bakeData.a), 1.0);
#elif defined(BAKE_BENT_NORMAL)
   gl_FragColor = vec4(bakeData.rgb, 1.0);
#elif defined(BAKE_DATA)
   const vec3 bentLocal = normalize(bakeData.rgb * 2.0 - vec3_splat(1.0));
   const vec3 bentWorld = normalize(mul(matWorld, vec4(bentLocal, 0.0)).xyz);
   gl_FragColor = vec4(octEncode(bentWorld), bakeData.a, length(v_worldPos));
#endif
}
