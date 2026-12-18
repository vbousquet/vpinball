// license:GPLv3+

$input a_position, a_normal, a_texcoord0
$output v_texcoord0
#ifdef STEREO
   $output v_eye
#endif

#include "common.sh"

uniform mat4 matWorld;
uniform vec4 u_bakeParams;
#ifdef STEREO
   uniform vec4 layer;
   uniform mat4 matRotViewProj[2];
   uniform vec4 cameraPosWorld[2];
   #define mRotViewProj    matRotViewProj[int(round(v_eye))]
   #define cCameraPosWorld cameraPosWorld[int(round(v_eye))].xyz
#else
   uniform mat4 matRotViewProj;
   uniform vec4 cameraPosWorld;
   #define mRotViewProj    matRotViewProj
   #define cCameraPosWorld cameraPosWorld.xyz
#endif

void main()
{
   #ifdef STEREO
      gl_Layer = gl_InstanceID;
      v_eye = layer.x + gl_InstanceID;
   #endif
   const vec4 pos = vec4(a_position, 1.0);
   const vec4 tpos = mul(matWorld, pos);
   // Camera-relative clip-space transform, matching vs_basic.sc.
   const vec3 wposRel = tpos.xyz - cCameraPosWorld;
   gl_Position = mul(mRotViewProj, vec4(wposRel, 1.0));
   // Small camera-space depth bias: bake geometry is consolidated/rest pose and can differ by a
   // few ulps from the original transformed meshes on coplanar surfaces.
   gl_Position.z -= u_bakeParams.y * gl_Position.w;
   v_texcoord0 = a_texcoord0;
}
