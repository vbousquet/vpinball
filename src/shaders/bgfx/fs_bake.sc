// license:GPLv3+

$input v_texcoord0, v_worldPos
#ifdef STEREO
   $input v_eye
#endif

#include "common.sh"

SAMPLER2D(tex_bake_atlas, 8);
SAMPLER2D(tex_bake_light_indices, 13);
SAMPLER2D(tex_bake_light_occlusion, 14);
uniform mat4 matWorld;
uniform vec4 u_bakeParams; // y: depth bias, z: inspected packed light id
uniform vec4 u_bakeLightParams; // zw: bake atlas dimensions

#include "bake_direct.sh"

vec3 bake_direct_hue(const float hue)
{
   return clamp(abs(mod(vec3_splat(hue * 6.0) + vec3(0.0, 4.0, 2.0), vec3_splat(6.0)) - vec3_splat(3.0)) - vec3_splat(1.0), vec3_splat(0.0), vec3_splat(1.0));
}

void main()
{
   const vec4 bakeData = texture2D(tex_bake_atlas, v_texcoord0);
#ifdef BAKE_UV
   gl_FragColor = vec4(bakeData.rgb, 1.0);
#elif defined(BAKE_AO)
   gl_FragColor = vec4(vec3_splat(bakeData.a), 1.0);
#elif defined(BAKE_BENT_NORMAL)
   gl_FragColor = vec4(bakeData.rgb, 1.0);
#elif defined(BAKE_DIRECT_LIGHT)
   vec2 weight;
   vec4 ids00, ids10, ids01, ids11;
   vec4 vis00, vis10, vis01, vis11;
   bake_direct_fetch_corners(v_texcoord0, u_bakeLightParams.zw, weight, ids00, ids10, ids01, ids11, vis00, vis10, vis01, vis11);
   const float packedLightId = u_bakeParams.z;
   const float visibility = bake_direct_filtered_visibility(packedLightId, weight, ids00, ids10, ids01, ids11, vis00, vis10, vis01, vis11);
   const float presence = bake_direct_filtered_presence(packedLightId, weight, ids00, ids10, ids01, ids11);
   const float influence = smoothstep(0.0, 1.0, presence);
   gl_FragColor = vec4(mix(vec3(0.02, 0.04, 0.12), vec3_splat(visibility), influence), 1.0);
#elif defined(BAKE_DIRECT_SLOTS)
   const vec4 ids = texNoLod(tex_bake_light_indices, v_texcoord0) * 255.0;
   float lightId = 0.0;
   if (ids.x > 0.5)
      lightId = ids.x;
   else if (ids.y > 0.5)
      lightId = ids.y;
   else if (ids.z > 0.5)
      lightId = ids.z;
   else if (ids.w > 0.5)
      lightId = ids.w;
   float occupied = 0.0;
   occupied += ids.x > 0.5 ? 1.0 : 0.0;
   occupied += ids.y > 0.5 ? 1.0 : 0.0;
   occupied += ids.z > 0.5 ? 1.0 : 0.0;
   occupied += ids.w > 0.5 ? 1.0 : 0.0;
   vec3 color = vec3_splat(0.0);
   BRANCH if (lightId > 0.5)
      color = bake_direct_hue(fract(lightId * 0.61803398875)) * mix(0.35, 1.0, occupied * 0.25);
   gl_FragColor = vec4(color, 1.0);
#endif
}
