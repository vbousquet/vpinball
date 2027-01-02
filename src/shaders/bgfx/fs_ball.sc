// license:GPLv3+

$input v_rayOriginView, v_rayDirView, v_rayOriginObj, v_rayDirObj // camera ray in view space and in unit sphere space (same ray parameter)
#ifdef STEREO
    $input v_eye
#endif


#include "common.sh"

#define NUM_BALL_LIGHTS 8

uniform mat4 orientation; // unit sphere object space to world space (rot * scale * translate)
#ifdef STEREO
    uniform mat4 matView[2];
    uniform mat4 matWorldView[2];
    uniform mat4 matWorldViewInverse[2];
    uniform mat4 matPrevViewProj[2];
    uniform mat4 matProj[2];
    uniform mat4 ballViewToObj[2];
    // FIXME v_eye needs to be flat interpolated, but if declared as such in varying.def.sc, DX11 will fail (OpenGL/Vulkan are good)
    #define mView             matView[int(round(v_eye))]
    #define mWorldView        matWorldView[int(round(v_eye))]
    #define mWorldViewInverse matWorldViewInverse[int(round(v_eye))]
    #define mPrevViewProj     matPrevViewProj[int(round(v_eye))]
    #define mProj             matProj[int(round(v_eye))]
    #define mBallViewToObj    ballViewToObj[int(round(v_eye))]
#else
    uniform mat4 matView;
    uniform mat4 matWorldView;
    uniform mat4 matWorldViewInverse;
    uniform mat4 matPrevViewProj;
    uniform mat4 matProj;
    uniform mat4 ballViewToObj;
    #define mView             matView
    #define mWorldView        matWorldView
    #define mWorldViewInverse matWorldViewInverse
    #define mPrevViewProj     matPrevViewProj
    #define mProj             matProj
    #define mBallViewToObj    ballViewToObj
#endif
#ifdef CLIP
    uniform vec4 clip_plane;
#endif

SAMPLER2D      (tex_ball_color, 0);     // base texture (used as a reflection map)
SAMPLER2D      (tex_env, 1);            // envmap
SAMPLER2D      (tex_diffuse_env, 2);    // envmap radiance
SAMPLER2D      (tex_ball_decal, 3);     // ball decal
SAMPLER2DSTEREO(tex_ball_playfield, 4); // playfield probe, mixed with based texture
SAMPLER2D      (tex_pbr_dfg, 11);    // GGX split-sum DFG LUT
SAMPLER2D      (tex_pbr_lights, 12); // packed Forward+ light records + cluster grid + index list (RGBA32F, texel fetch)

uniform vec4 pbrLightGrid;  // xy: cluster grid origin (table pos), z: inverse cell size, w: cell count x
uniform vec4 pbrLightGrid2; // x: cell count y, y: light count (0: legacy lighting path)

uniform vec4 u_basic_shade_mode;
#define doMetal             (u_basic_shade_mode.x)
#define doNormalMapping     (u_basic_shade_mode.y)
#define doRefractions       (u_basic_shade_mode.z != 0.0)

#include "material.sh"

uniform vec4  invTableRes_reflection;
uniform vec4  w_h_disableLighting; 
#define disableLighting (w_h_disableLighting.z != 0.)

// Ball lights: as DoPointLight, except for the glossy highlight:
// - lights are spheres (radius in lightEmission[i].w, 0 for the table lights): seen from the shaded point, a sphere covers a disc of
//   angular radius a (sin a = radius / distance), whose variance a^2/4 per axis (a^2/16 around the half vector) adds to the 1/n
//   of the Blinn-Phong lobe cos^n, the (n+1)/8 normalization keeping the energy as the lobe widens
// - the highlight fades where the playfield reflection probe already shows the light (below the ball, like inserts), by the probe
//   weight of the reflected direction pointing at the light (probeNormal: playfield normal, probeStrength: 0 where the probe is unused)
#ifdef STEREO
vec3 DoBallLight(const vec3 pos, const vec3 N, const vec3 V, const vec3 diffuse, const vec3 glossy, const float edge, const float glossyPower, const int i, const bool is_metal, const vec3 probeNormal, const float probeStrength, const float v_eye)
#else
vec3 DoBallLight(const vec3 pos, const vec3 N, const vec3 V, const vec3 diffuse, const vec3 glossy, const float edge, const float glossyPower, const int i, const bool is_metal, const vec3 probeNormal, const float probeStrength)
#endif
{
   const vec3 lightDir = ( mul(mView, vec4(lightPos[i].xyz, 1.0)) ).xyz - pos;
   const float sqrl_lightDir = dot(lightDir,lightDir);
   const vec3 L = lightDir * inversesqrt(sqrl_lightDir);
   const float NdotL = dot(N, L);
   vec3 Out = vec3(0.0,0.0,0.0);

   // compute diffuse color (lambert with optional rim/wrap component)
   if (!is_metal && (NdotL + Roughness_WrapL_Edge_Thickness.y > 0.0))
      Out = diffuse * ((NdotL + Roughness_WrapL_Edge_Thickness.y) / sqr(1.0+Roughness_WrapL_Edge_Thickness.y));

   // add glossy component, of the lobe widened by the light size
   BRANCH if (NdotL > 0.0)
   {
      const vec3 H = normalize(L + V); // half vector
      const float NdotH = dot(N, H);
      const float LdotH = dot(L, H);
      if ((NdotH > 0.0) && (LdotH > 0.0) /*&& (VdotH > 0.0)*/) // as VdotH = LdotH
      {
         const float power = glossyPower / (1.0 + glossyPower * min(sqr(lightEmission[i].w) / sqrl_lightDir, 1.0) * (1.0/16.0));
         const float probe = probeStrength * smoothstep(0.0, 0.15, -dot(probeNormal, L)); // probe weight of main, for the reflected direction L
         Out += (1.0 - probe) * FresnelSchlick(glossy, LdotH, edge) * (((power + 1.0) * 0.125) * pow(NdotH, power) * GlossyVisibility(NdotL, dot(N, V), power)); // VdotH was factored out here, as it cancels with the masking!
      }
   }

   float fAtten = saturate(1.0 - sqrl_lightDir*sqrl_lightDir/(cAmbient_LightRange.w*cAmbient_LightRange.w*cAmbient_LightRange.w*cAmbient_LightRange.w));
   fAtten = fAtten*fAtten/(sqrl_lightDir + 1.0);

   vec3 ambient = glossy;
   if (!is_metal)
       ambient += diffuse;

   const vec3 result = Out * lightEmission[i].rgb * fAtten + ambient * cAmbient_LightRange.xyz;
   if (fDisableLighting_top_below.x != 0.0)
       return mix(result,diffuse,fDisableLighting_top_below.x);
   else
       return result;
}

#ifdef STEREO
vec3 ballLightLoop(const vec3 pos, vec3 N, vec3 V, vec3 diffuse, vec3 glossy, const vec3 specular, const float edge, const bool is_metal, const vec3 probeNormal, const float probeStrength, const float v_eye)
#else
vec3 ballLightLoop(const vec3 pos, vec3 N, vec3 V, vec3 diffuse, vec3 glossy, const vec3 specular, const float edge, const bool is_metal, const vec3 probeNormal, const float probeStrength)
#endif
{
   // N and V must be already normalized by the caller

   // N = normalize(N);
   // V = normalize(V);

   // normalize BRDF layer inputs //!! use diffuse = (1-glossy)*diffuse instead?
   const float diffuseMax = max(diffuse.x,max(diffuse.y,diffuse.z));
   const float glossyMax = max(glossy.x,max(glossy.y,glossy.z));
   const float specularMax = max(specular.x,max(specular.y,specular.z)); //!! not needed as 2nd layer only so far
   const float sum = diffuseMax + glossyMax; //+ specularMax
   if(sum > 1.0)
   {
      const float invsum = 1.0/sum;
      diffuse  *= invsum;
      glossy   *= invsum;
      //specular *= invsum;
   }

   vec3 color = vec3(0.0, 0.0, 0.0);

   BRANCH if((!is_metal && (diffuseMax > 0.0)) || (glossyMax > 0.0))
      for(int i = 0; i < NUM_LIGHTS + NUM_BALL_LIGHTS; i++)  
          #ifdef STEREO
             color += DoBallLight(pos, N, V, diffuse, glossy, edge, Roughness_WrapL_Edge_Thickness.x, i, is_metal, probeNormal, probeStrength, v_eye); // no clearcoat needed as only pointlights so far
          #else
             color += DoBallLight(pos, N, V, diffuse, glossy, edge, Roughness_WrapL_Edge_Thickness.x, i, is_metal, probeNormal, probeStrength); // no clearcoat needed as only pointlights so far
          #endif

   BRANCH if(!is_metal && (diffuseMax > 0.0))
      color += DoEnvmapDiffuse(normalize(mul(vec4(N, 0.0), mView).xyz), diffuse); // trafo back to world for lookup into world space envmap // actually: mul(vec4(N, 0.0), matViewInverseInverseTranspose)

   if(specularMax > 0.0)
      color += specular; //!! blend? //!! Fresnel with 1st layer?

   return color;
}

// PBR shading (step 10 of the renderer evolution plan): the ball joins the coherent lighting model of the
// scene parts. A pinball is polished chrome steel: metallic, its color tinting the reflection (matching the
// legacy reflection multiplied by the ball color). The roughness is the one of a mirror polished ball bearing
// (the depth prepass reflection attributes of the ball use the same value): the earlier 0.25 matched the peak
// of the legacy Blinn-Phong power of 512 by the usual exponent equivalence, but the GGX tails spread far more
// energy out of the peak than Blinn does, so the highlight read as brushed metal instead of the tight intense
// bulb image a mirror ball shows.
// Lighting shares the Forward+ clustered light grid, the GGX evaluation with the
// emitter-radius representative point of the scene parts, and the split-sum multiscatter composition weighting
// the reflection radiance. The legacy light array path below is the fallback when the PBR pipeline is off.
#define BALL_ROUGHNESS 0.05
#define BALL_METALLIC 1.0

vec4 ball_light_texel(const int idx)
{
   return texelFetch(tex_pbr_lights, ivec2(idx & 255, idx >> 8), 0);
}

// Forward+ clustered direct lighting, simplified from fs_pbr for the ball: no baked visibility (balls are
// dynamic, they are not in the light bake), no transmission, no clearcoat. World-space evaluation, the light
// grid being built over the table XY plane (2D culling only: the attenuation stays 3D, so balls raised on
// ramps are still lit correctly).
vec3 ball_pbr_direct(const vec3 wPos, const vec3 wN, const vec3 wV, const vec3 diffuse, const vec3 F0, const float roughness, out vec3 specOut)
{
   specOut = vec3_splat(0.0);
   vec3 acc = vec3_splat(0.0);
   const vec2 cellf = clamp((wPos.xy - pbrLightGrid.xy) * pbrLightGrid.z, vec2_splat(0.0),
      vec2(pbrLightGrid.w - 1.0, pbrLightGrid2.x - 1.0));
   const vec4 cell = ball_light_texel(768 + int(cellf.y) * int(pbrLightGrid.w) + int(cellf.x));
   const int start = int(cell.x);
   const int count = min(int(cell.y), 16);
   const float a = roughness * roughness;
   const float a2 = a * a;
   const float NdotV = saturate(dot(wN, wV));
   const float f90 = saturate(dot(F0, vec3_splat(16.5)));
   // Direct multiscattering compensation, coherent with the scene parts (see fs_pbr)
   const vec2 dfgV = texture2DLod(tex_pbr_dfg, vec2(NdotV, roughness), 0.0).xy;
   const float EssV = max(dfgV.x + dfgV.y, 1e-4);
   const vec3 msComp = vec3_splat(1.0) + F0 * vec3_splat(1.0 / EssV - 1.0);
   for (int i = 0; i < count; i++)
   {
      const int li = int(ball_light_texel(1792 + start + i).x);
      const vec4 lPos = ball_light_texel(li * 3);
      const vec4 lRad = ball_light_texel(li * 3 + 1);
      const vec4 lShape = ball_light_texel(li * 3 + 2);
      const vec3 dl = lPos.xyz - wPos;
      const float dist2 = dot(dl, dl);
      // Windowed inverse square attenuation, smooth cutoff at the light range
      const float rangeRatio = dist2 / (lPos.w * lPos.w);
      const float x = saturate(1.0 - rangeRatio * rangeRatio);
      if (x <= 0.0)
         continue;
      const vec3 l = dl * inversesqrt(dist2);
      const float NdotLraw = dot(wN, l);
      const float NdotL = saturate(NdotLraw);
      // Karis' representative point on the spherical emitter, preserving the authored emitter size
      const vec3 R = reflect(-wV, wN);
      const vec3 centerToRay = dot(dl, R) * R - dl;
      const float closestScale = saturate(lShape.x / max(length(centerToRay), 1e-5));
      const vec3 closestPoint = dl + centerToRay * closestScale;
      const float distSpec2 = max(dot(closestPoint, closestPoint), 1e-8);
      const vec3 lSpec = closestPoint * inversesqrt(distSpec2);
      const float NdotLSpecRaw = dot(wN, lSpec);
      const float NdotLSpec = saturate(NdotLSpecRaw);
      // A finite emitter can contribute specularly even when its center is below the shading horizon
      if (NdotLraw <= 0.0 && NdotLSpecRaw <= 0.0)
         continue;
      const vec3 h = normalize(lSpec + wV);
      const float NdotH = saturate(dot(wN, h));
      const float VdotH = saturate(dot(wV, h));
      // GGX D + Schlick F + height-correlated Smith visibility, spherical-area energy normalization
      const float sinAlpha = saturate(lShape.x * inversesqrt(distSpec2) * (1.0 - a));
      const float widenedA2 = a2 + 0.25 * sinAlpha * (3.0 * a + sinAlpha) / (VdotH + 0.001);
      const float sphereEnergy = a2 / max(widenedA2, 1e-6);
      const float denom = NdotH * NdotH * (a2 - 1.0) + 1.0;
      const float D = sphereEnergy * a2 / (PI * denom * denom);
      const vec3 F = F0 + (vec3_splat(f90) - F0) * pow(1.0 - VdotH, 5.0);
      const float gv = NdotLSpec * sqrt(NdotV * NdotV * (1.0 - a2) + a2);
      const float gl = NdotV * sqrt(NdotLSpec * NdotLSpec * (1.0 - a2) + a2);
      const float G = 0.5 / max(gv + gl, 1e-6);
      const vec3 light = lRad.rgb * (x * x / dist2);
      specOut += msComp * D * F * G * light * NdotLSpec * step(0.0, NdotLSpecRaw);
      // Diffuse from the emitter center (zero for the chrome compatibility mapping, kept for generality)
      const vec3 hDiffuse = normalize(l + wV);
      const float VdotHDiffuse = saturate(dot(wV, hDiffuse));
      const vec3 FDiffuse = F0 + (vec3_splat(f90) - F0) * pow(1.0 - VdotHDiffuse, 5.0);
      acc += diffuse * ((vec3_splat(1.0) - FDiffuse) * NdotL * (1.0 / PI)) * light;
   }
   return acc;
}

vec3 BallReflectionDerivative(const vec3 rayOriginObjDer, const vec3 rayDirObjDer, const vec3 rayOriginViewDer, const vec3 rayDirViewDer,
    const vec3 rayDirObj, const vec3 rayOriginView, const vec3 rayDirView, const vec3 hitView,
    const vec3 nObj, const vec3 nViewUnnormalized, const vec3 N, const vec3 V, const float tHit, const mat4 ballViewToObjMat)
{
    const float hitDen0 = dot(nObj, rayDirObj);
    const float hitDen = min(hitDen0, -1e-6);
    const float tDer = -dot(nObj, rayOriginObjDer + tHit * rayDirObjDer) / hitDen;
    const vec3 hitObjDer = rayOriginObjDer + tDer * rayDirObj + tHit * rayDirObjDer;
    const vec3 nUnnormalizedDer = mul(vec4(hitObjDer, 0.0), ballViewToObjMat).xyz;
    const float invLenN = inversesqrt(dot(nViewUnnormalized, nViewUnnormalized));
    const vec3 nDer = (nUnnormalizedDer - N * dot(nUnnormalizedDer, N)) * invLenN;
    const vec3 hitViewDer = rayOriginViewDer + tDer * rayDirView + tHit * rayDirViewDer;
    const vec3 vDirDer = -hitViewDer;
    const float invLenV = inversesqrt(dot(hitView, hitView));
    const vec3 vDer = (vDirDer - V * dot(vDirDer, V)) * invLenV;
    const float vDotN = dot(V, N);
    const float vDotNDer = dot(vDer, N) + dot(V, nDer);
    return vDer - 2.0 * (vDotNDer * N + vDotN * nDer);
}

vec2 EquirectangularUvDerivative(const vec3 ray, const vec3 rayDer)
{
    const float invLen2 = 1.0 / max(dot(ray.xy, ray.xy), 1e-6);
    const float lonDer = (ray.x * rayDer.y - ray.y * rayDer.x) * invLen2;
    const float z = clamp(ray.z, -1.0, 1.0);
    const float latDer = -rayDer.z * inversesqrt(max(1.0 - z * z, 1e-6));
    return vec2(lonDer * (0.5 / PI), latDer * (1.0 / PI));
}

vec2 SphericalUvDerivative(const vec3 ray, const vec3 rayDer)
{
    const float z1 = max(1.0 - ray.z, 1e-6);
    const float m = 0.3535533905932737622 * inversesqrt(z1);
    const float mDer = 0.5 * m * rayDer.z / z1;
    return vec2(-(mDer * ray.x + m * rayDer.x), -(mDer * ray.y + m * rayDer.y));
}

void main()
{
    // Analytic raycast of the unit sphere, in its own space (so the anti stretch ellipsoid comes for free): exact silhouette, surface point and normal
    const vec3 o_o = v_rayOriginObj;
    const vec3 d_o = v_rayDirObj;
    // Numerically stable form, for balls small relative to their distance: with a normalized direction, the squared
    // distance of the ray to the center is computed directly instead of as a difference of large terms
    const float invLenD = inversesqrt(dot(d_o, d_o));
    const vec3 dir = d_o * invLenD;
    const float b = dot(o_o, dir);
    const vec3 h = o_o - b * dir; // ray point closest to the center
    const float discr = 1.0 - dot(h, h);
    // Analytic silhouette antialiasing: fade out the coverage over ~1 pixel around the outline (discr is 0 there)
    const float coverage = saturate(discr / max(fwidth(discr), 1e-7) + 0.5);
    const vec3 rayOriginObjDx = dFdx(v_rayOriginObj);
    const vec3 rayOriginObjDy = dFdy(v_rayOriginObj);
    const vec3 rayDirObjDx = dFdx(v_rayDirObj);
    const vec3 rayDirObjDy = dFdy(v_rayDirObj);
    const vec3 rayOriginViewDx = dFdx(v_rayOriginView);
    const vec3 rayOriginViewDy = dFdy(v_rayOriginView);
    const vec3 rayDirViewDx = dFdx(v_rayDirView);
    const vec3 rayDirViewDy = dFdy(v_rayDirView);
    // Evaluated before the discards (for a ray missing the sphere, at its closest point): the decal gradients need every
    // pixel of each 2x2 quad
    const float t_dir = -b - (discr > 0.0 ? sqrt(discr) : 0.0); // along the normalized direction
    const vec3 n_obj = normalize(o_o + t_dir * dir); // hit point on the unit sphere = exact normal
    const float t_hit = t_dir * invLenD; // ray parameter, shared with view space

    // Decal UV, reproducing the ball mesh UVs, with explicit gradients: implicit ones jump where the longitude wraps
    // (at +-pi, and u at 1), selecting the smallest mip along a meridian. The longitude gradient is derived from the
    // normal instead, d(atan2(y, x)) = (x dy - y dx) / (x^2 + y^2), which has no wrap (clamped to pi like a wrapped
    // difference, as it grows unbounded at the poles)
    const vec2 decalUV = vec2(fract(0.5935 + atan2(n_obj.y, n_obj.x) * 0.1339), 0.5 + asin(clamp(n_obj.z, -1., 1.)) * 0.2678);
    const vec2 nxyDx = dFdx(n_obj.xy);
    const vec2 nxyDy = dFdy(n_obj.xy);
    const float invLen2 = 1.0 / max(dot(n_obj.xy, n_obj.xy), 1e-6);
    const float dLonX = clamp((n_obj.x * nxyDx.y - n_obj.y * nxyDx.x) * invLen2, -3.14159265, 3.14159265);
    const float dLonY = clamp((n_obj.x * nxyDy.y - n_obj.y * nxyDy.x) * invLen2, -3.14159265, 3.14159265);
    const vec2 decalDx = vec2(dLonX * 0.1339, dFdx(decalUV.y));
    const vec2 decalDy = vec2(dLonY * 0.1339, dFdy(decalUV.y));

    const vec3 hit_view = v_rayOriginView + t_hit * v_rayDirView;
    // Normals transform by the transpose of the inverse transform (normalized as it is not orthonormal with anti stretch)
    const vec3 nViewUnnormalized = mul(vec4(n_obj, 0.0), mBallViewToObj).xyz;
    const vec3 N = normalize(nViewUnnormalized);
    const vec3 V = normalize(/*camera=0,0,0,1*/-hit_view);
    const vec3 R = reflect(V, N);
    // Probe UV and its gradients before the discards too, like the decal UV
    // No need to normalize here since the matWorldView matrix is normal (world is identity and view is always orthonormal)
    // No need to use a dedicated 'normal' matrix since the matWorldView is orthonormal (world is identity and view is always orthonormal)
    //const vec3 playfield_normal = normalize(mul(vec4(0.,0.,1.,0.), mWorldViewInverse).xyz); //!! normalize necessary? // actually: mul(vec4(0.,0.,1.,0.), mWorldViewInverseTranspose), but optimized to save one matrix
    const vec3 playfield_normal = mul(mWorldView, vec4(0.,0.,1.,0.)).xyz;
    //const vec3 playfield_normal = mWorldView[2].xyz;
    const float NdotR = dot(playfield_normal, R);

    const vec3 playfield_p0 = mul(mWorldView, vec4(/*playfield_pos=*/0.,0.,0.,1.0)).xyz;
    //const vec3 playfield_p0 = mWorldView[3].xyz;
    const float t = dot(playfield_normal, hit_view - playfield_p0) / NdotR;
    const vec3 playfield_hit = hit_view - t * R;

    // New implementation: use previous frame as a reflection probe instead of computing a simplified render (this is faster and more accurate, support playfield mesh, lighting,... but there can be artefacts, with self reflection,...)
    // Move the hit point back to world space, then reproject it with the view-projection the previous frame was rendered with
    const vec4 playfield_hit_world = mul(mWorldViewInverse, vec4(playfield_hit, 1.0));
    const vec4 proj = mul(mPrevViewProj, playfield_hit_world);
    #if TEX_V_IS_UP
        // OpenGL and OpenGL ES have reversed render targets
        const vec2 uvp = vec2(0.5, 0.5) + proj.xy               * (0.5 / proj.w);
    #else
        const vec2 uvp = vec2(0.5, 0.5) + vec2(proj.x, -proj.y) * (0.5 / proj.w);
    #endif
    const vec2 probeDx = dFdx(uvp) * 0.5;
    const vec2 probeDy = dFdy(uvp) * 0.5;

    if (coverage <= 0.0)
        discard;
    if (t_hit <= 0.0) // Before the ray origin, that is in front of the near plane: clipped like the rest of the frame
        discard;
    #ifdef CLIP
    // Test the clip plane at the analytic surface point (not at the impostor quad depth)
    if (dot(clip_plane, vec4(mul(orientation, vec4(n_obj, 1.0)).xyz, 1.0)) < 0.0)
       discard;
    #endif

    // Exact per pixel depth of the analytic hit
    const vec4 hit_clip = mul(mProj, vec4(hit_view, 1.0));
    #if BGFX_SHADER_LANGUAGE_GLSL || BGFX_SHADER_LANGUAGE_ESSL
        gl_FragDepth = 0.5 + 0.5 * (hit_clip.z / hit_clip.w);
    #else
        gl_FragDepth = hit_clip.z / hit_clip.w;
    #endif

    const vec3 reflectionDx = BallReflectionDerivative(rayOriginObjDx, rayDirObjDx, rayOriginViewDx, rayDirViewDx,
        d_o, v_rayOriginView, v_rayDirView, hit_view, n_obj, nViewUnnormalized, N, V, t_hit, mBallViewToObj);
    const vec3 reflectionDy = BallReflectionDerivative(rayOriginObjDy, rayDirObjDy, rayOriginViewDy, rayDirViewDy,
        d_o, v_rayOriginView, v_rayDirView, hit_view, n_obj, nViewUnnormalized, N, V, t_hit, mBallViewToObj);

    vec3 ballImageColor;
    #ifdef EQUIRECTANGULAR
        // Equirectangular Map Reflections
        // trafo back to world for lookup into world space envmap
        // mView is always an orthonormal matrix, so no need to normalize after transform
        const vec3 rv = /*normalize*/(mul(vec4(-R,0.0), mView).xyz);
        const vec3 rvDx = mul(vec4(-reflectionDx, 0.0), mView).xyz;
        const vec3 rvDy = mul(vec4(-reflectionDy, 0.0), mView).xyz;
        const vec2 uv = ray_to_equirectangular_uv(rv);
        const vec2 envDx = EquirectangularUvDerivative(rv, rvDx);
        const vec2 envDy = EquirectangularUvDerivative(rv, rvDy);
        ballImageColor = texture2DGrad(tex_ball_color, uv, envDx, envDy).rgb;
    #else
        // Spherical Map Reflections
        // calculate the intermediate value for the final texture coords. found here http://www.ozone3d.net/tutorials/glsl_texturing_p04.php
        const float m = (1.0 - R.z > 0.) ? 0.3535533905932737622 * inversesqrt(1.0 - R.z) : 0.; // 0.353...=0.5/sqrt(2)
        const vec2 uv = vec2(0.5 - m * R.x, 0.5 - m * R.y);
        const vec2 envDx = SphericalUvDerivative(R, reflectionDx);
        const vec2 envDy = SphericalUvDerivative(R, reflectionDy);
        ballImageColor = texture2DGrad(tex_ball_color, uv, envDx, envDy).rgb;
    #endif

    const vec4 decalColorT = texture2DGrad(tex_ball_decal, decalUV, decalDx, decalDy);
    vec3 decalColor = decalColorT.rgb;
    #ifndef DECAL
        // decal texture is an alpha scratch texture and must be added to the ball texture
        // the strength of the scratches totally rely on the alpha values.
        decalColor *= decalColorT.a;
        ballImageColor += decalColor;
    #else
        ballImageColor = ScreenHDR(ballImageColor, decalColor);

    #endif

    BRANCH if (disableLighting)
    {
       gl_FragColor = vec4(ballImageColor,cBase_Alpha.a * coverage);
       return;
    }

    #ifndef DECAL
        ballImageColor *= fenvEmissionScale_TexWidth.x;
    #else
        ballImageColor *= 0.5*fenvEmissionScale_TexWidth.x; //!! 0.5=magic
    #endif

    // Level 0 fetches (the previous frame render has no mips)
    const vec3 playfieldColor = 0.0625 * (
          texStereoNoLod(tex_ball_playfield, uvp - probeDx - probeDy).rgb
        + texStereoNoLod(tex_ball_playfield, uvp + probeDx - probeDy).rgb
        + texStereoNoLod(tex_ball_playfield, uvp - probeDx + probeDy).rgb
        + texStereoNoLod(tex_ball_playfield, uvp + probeDx + probeDy).rgb
        + 2.0 * texStereoNoLod(tex_ball_playfield, uvp - probeDy).rgb
        + 2.0 * texStereoNoLod(tex_ball_playfield, uvp + probeDx).rgb
        + 2.0 * texStereoNoLod(tex_ball_playfield, uvp + probeDy).rgb
        + 2.0 * texStereoNoLod(tex_ball_playfield, uvp - probeDx).rgb
        + 4.0 * texStereoNoLod(tex_ball_playfield, uvp).rgb
    ); // a bit of supersampling, not strictly needed, but a bit better and not that costly

    // we don't clamp sampling outside the playfield (costly and no real visual impact)
    // const vec2 uv = mul(mWorldViewInverse, vec4(playfield_hit, 1.0)).xy * invTableRes_reflection.xy;
    // && !(uv.x < 0.1 && uv.y < 0.1 && uv.x > 0.9 && uv.y > 0.9)
    // outside of previous render => no probe (we could use sampling techniques to optimize a bit)
    // t < 0.0 may happen in some situation where ball intersects the playfield and the reflected point is inside the ball (like in kicker)
    const bool probeValid = !(uvp.x < 0. || uvp.x > 1. || uvp.y < 0. || uvp.y > 1.) && !(t <= 0.);

    // Uses select, not a branch due to fxc (DX9, BGFX D3D11) moving the probe taps and their derivatives into a branch, where they are undefined:
    // NdotR allows to fade between playfield (down) and environment (up)
    const vec3 probedColor = mix(ballImageColor, playfieldColor, smoothstep(0.0, 0.15, NdotR) * invTableRes_reflection.z);
    ballImageColor = probeValid ? probedColor : ballImageColor;

    // We can face infinite reflections (ball->playfield->ball->playfield->...) which would overflow, or very bright dots that would cause lighting artefacts, so we saturate to an arbitrary value
    ballImageColor = min(ballImageColor, vec3(15., 15., 15.));

    BRANCH if (pbrLightGrid2.y > 0.0)
    {
       // Coherent PBR shading: chrome steel, the ball color tinting the reflection (the compatibility mapping
       // of the legacy reflection multiplied by the ball color). Scratches in the decal alpha widen the lobe
       // instead of the legacy flat reflection reduction: the decal is the scratch marks themselves (additive,
       // alpha weighted), so their luminance is the scratch intensity — bright marks roughen, clean chrome
       // keeps the mirror base roughness.
       float roughness = BALL_ROUGHNESS;
       #ifndef DECAL
          const float scratch = (decalColor.x + decalColor.y + decalColor.z) * (1.0 / 3.0);
          roughness = clamp(roughness + 0.5 * scratch, 0.045, 1.0);
       #endif
       const vec3 baseColor = cBase_Alpha.rgb;
       const vec3 F0 = mix(vec3_splat(0.04), baseColor, vec3_splat(BALL_METALLIC));
       const vec3 diffuseColor = baseColor * (1.0 - BALL_METALLIC);

       // World-space evaluation, the light grid and the environment being world space (orthonormal inverse transforms)
       const vec3 hit_world = mul(mWorldViewInverse, vec4(hit_view, 1.0)).xyz;
       const vec3 wN = mul(vec4(N, 0.0), mView).xyz;
       const vec3 wV = normalize(mul(vec4(V, 0.0), mView).xyz);

       // Indirect: the reflection radiance (authored reflection map blended with the playfield probe, the ball's
       // reflection receiver role) weighted by the split-sum directional albedo with the multiscatter composition,
       // replacing the legacy flat multiply by the ball color (no view dependence, no energy normalization)
       const float NdotV = saturate(dot(wN, wV));
       const vec2 dfg = texture2DLod(tex_pbr_dfg, vec2(NdotV, roughness), 0.0).xy;
       const float f90 = saturate(dot(F0, vec3_splat(16.5)));
       const vec3 Fss = F0 * dfg.x + vec3_splat(f90) * dfg.y;
       const float Ess = dfg.x + dfg.y;
       const float Ems = 1.0 - Ess;
       const vec3 Favg = F0 + (vec3_splat(f90) - F0) * (1.0 / 21.0);
       const vec3 Fms = Ems * Fss * Favg / (vec3_splat(1.0) - Ems * Favg);

       vec3 specDirect;
       vec3 color = ball_pbr_direct(hit_world, wN, wV, diffuseColor, F0, roughness, specDirect);
       color += specDirect;
       color += ballImageColor * (Fss + Fms);
       gl_FragColor.rgb = color;
    }
    else
    {
       // Legacy lighting path (PBR pipeline disabled)
       vec3 diffuse = cBase_Alpha.rgb*0.075;
       #ifndef DECAL
           diffuse *= decalColor; // scratches make the material more rough
       #endif

       const vec3 glossy = max(diffuse*2.0, vec3(0.1,0.1,0.1)); //!! meh

       vec3 specular = ballImageColor * cBase_Alpha.rgb; //!! meh, too, as only added in ballLightLoop anyhow
       #ifndef DECAL
          specular *= vec3(1.,1.,1.)-decalColor; // see above
       #endif

       #ifdef STEREO
          gl_FragColor.rgb = ballLightLoop(hit_view, N, V, diffuse, glossy, specular, 1.0, false, playfield_normal, probeValid ? invTableRes_reflection.z : 0.0, v_eye);
       #else
          gl_FragColor.rgb = ballLightLoop(hit_view, N, V, diffuse, glossy, specular, 1.0, false, playfield_normal, probeValid ? invTableRes_reflection.z : 0.0);
       #endif
    }
    gl_FragColor.a = cBase_Alpha.a * coverage;
}
