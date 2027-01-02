// license:GPLv3+

// Physically based material shader (Forward+):
// - base color / alpha from tex_base_color * cBase_Alpha * staticColor_Alpha
// - tangent space normal mapping through tex_base_normalmap
// - packed ORM (occlusion/roughness/metallic) from tex_pbr_orm multiplied by the material factors
// - emission from tex_pbr_emission * pbrEmission
// - indirect diffuse lighting from the prefiltered irradiance envmap (tex_diffuse_env)
// - indirect specular from the GGX convolved envmap chain (tex_pbr_env), evaluated in-shader and weighted by the split-sum approximation
//   (DFG LUT + multiscattering compensation + Lagarde's specular occlusion)
// - thin-surface translucency: backlit transmission through printed/clear plastics, masked by the ORM alpha channel
// - TRANSPARENT variant outputs premultiplied radiance (ONE/INVSRC_ALPHA blend state)
//
// Defines: TEX (base color texture), AT (alpha test), TRANSPARENT (premultiplied blend output),
//          BAKE_UV (baked environment occlusion/bent normals from the bake atlas), CLIP, STEREO

$input v_worldPos, v_tablePos, v_normal, v_texcoord0
#ifdef BAKE_UV
    $input v_bakeUV
#endif
#ifdef STEREO
    $input v_eye
#endif
#ifdef CLIP
    $input v_clipDistance
#endif

#include "common.sh"

#define NUM_BALL_LIGHTS 0 // just to avoid having too much constant mem allocated

#ifdef TEX
SAMPLER2D      (tex_base_color, 0); // base color
#endif
SAMPLER2D      (tex_pbr_env, 5); // GGX convolved envmap chain (split-sum prefilter)
SAMPLER2D      (tex_diffuse_env, 2); // envmap radiance
SAMPLER2D      (tex_base_normalmap, 4); // normal map
SAMPLER2D      (tex_pbr_orm, 8); // packed occlusion/roughness/metallic map
#ifdef BAKE_UV
SAMPLER2D      (tex_pbr_bake_atlas, 3); // baked AO/bent-normal atlas, sampled with the receiver bake UVs
SAMPLER2D      (tex_bake_light_indices, 13); // baked direct light slot indices (light index + 1 in each byte)
SAMPLER2D      (tex_bake_light_occlusion, 14); // per-slot baked direct light visibility
uniform vec4 u_bakeParams; // w: bake shading enable
uniform vec4 u_bakeLightParams; // x: direct light slot count, y: direct light occlusion enable, zw: bake atlas dimensions
uniform mat4 u_bakeNormalMatrix; // playfield-space bent normal to the shading frame
#include "bake_direct.sh"
#endif
SAMPLER2D      (tex_pbr_emission, 9); // emission map
SAMPLER2D      (tex_pbr_dfg, 11); // GGX split-sum DFG LUT
SAMPLER2D      (tex_pbr_lights, 12); // packed light records + cluster grid + index list (RGBA32F, texel fetch)

#ifdef STEREO
    uniform mat4 matView[2];
    uniform mat4 matWorldView[2];
    uniform mat4 matWorldViewInverseTranspose[2];
    uniform vec4 cameraPosWorld[2];
    #define mView                      matView[int(round(v_eye))]
    #define mWorldView                 matWorldView[int(round(v_eye))]
    #define mWorldViewInverseTranspose matWorldViewInverseTranspose[int(round(v_eye))]
    #define cCameraPosWorld            cameraPosWorld[int(round(v_eye))].xyz
#else
    uniform mat4 matView;
    uniform mat4 matWorldView;
    uniform mat4 matWorldViewInverseTranspose;
    uniform vec4 cameraPosWorld;
    #define mView                      matView
    #define mWorldView                 matWorldView
    #define mWorldViewInverseTranspose matWorldViewInverseTranspose
    #define cCameraPosWorld            cameraPosWorld.xyz
#endif

uniform vec4 u_basic_shade_mode;
#define doNormalMapping     (u_basic_shade_mode.y != 0.0)
#define noMipMaps           (u_basic_shade_mode.w != 0.0)

uniform vec4 cBase_Alpha;
uniform vec4 staticColor_Alpha;
#ifdef AT
uniform vec4 alphaTestValue; // FIXME Actually float but extended to vec4 for BGFX
#endif

uniform vec4 w_h_height;

uniform vec4 cAmbient_LightRange;
uniform vec4 fenvEmissionScale_TexWidth; // vec2 extended to vec4 for BGFX

uniform vec4 fDisableLighting_top_below; // vec2 extended to vec4 for BGFX

uniform vec4 lightCenter_doShadow;

uniform vec4 pbrFactors;
#define pbrMetallicFactor  (pbrFactors.x)
#define pbrOcclusionFactor (pbrFactors.y)
#define pbrRoughnessFactor (pbrFactors.z)
// w: diagnostic shading term isolation bitmask (conformance test harness, 31 = full shading)
#define pbrShadingMask (pbrFactors.w)

uniform vec4 pbrEmission; // rgb: emission color, w: emission intensity
uniform vec4 pbrClearcoat; // x: clearcoat amount (dielectric coat, F0 0.04), y: clearcoat roughness
#define pbrCcAmount (pbrClearcoat.x)
#define pbrCcRoughness (pbrClearcoat.y)
uniform vec4 pbrMapFlags; // x: ORM map bound, y: emission map bound, z: thin surface transmission (material wrap lighting)
#define hasORMMap      (pbrMapFlags.x != 0.0)
#define hasEmissionMap (pbrMapFlags.y != 0.0)
#define pbrTransmission (pbrMapFlags.z)
#define pbrSpecAAVarianceScale (pbrMapFlags.w)

uniform vec4 pbrLightGrid;  // xy: cluster grid origin (table pos), z: inverse cell size, w: cell count x
uniform vec4 pbrLightGrid2; // x: cell count y, y: light count

#include "ball_shadows.sh"

vec3 pbr_normal_map(const vec3 N, const vec3 pos, const vec2 uv, out float filteredLen)
{
   vec3 tn;
   if (noMipMaps)
      tn = texNoLod(tex_base_normalmap, uv).xyz * (255./127.) - (128./127.);
   else
      tn = texture2D(tex_base_normalmap, uv).xyz * (255./127.) - (128./127.);

   // Length of the filtered sample before renormalization: linear filtering and mipmapping average the
   // microfacet directions, so the shortening directly measures the normal variance inside the pixel
   // footprint (Toksvig). Note that unnormalized texel storage also shortens single-texel samples, so
   // this measure slightly overestimates variance at magnification for such content.
   filteredLen = length(tn);

   // PBR normal maps are always tangent space
   return normalize(mul(TBN_trafo(N, pos, uv), tn).xyz);
}

// Lambertian diffuse split-sum weight: the irradiance is preconvolved with /PI baked in
#ifdef BAKE_UV
   #define PBR_BENT_PARAM , const vec3 bentW
   #define PBR_BENT_ARG , bentW
#else
   #define PBR_BENT_PARAM
   #define PBR_BENT_ARG
#endif
#ifdef STEREO
vec3 pbr_indirect_diffuse(const vec3 N, const vec3 albedo, const vec3 kd, const float ao, const float v_eye PBR_BENT_PARAM)
#else
vec3 pbr_indirect_diffuse(const vec3 N, const vec3 albedo, const vec3 kd, const float ao PBR_BENT_PARAM)
#endif
{
   // trafo back to world for lookup into world space envmap (mView is orthonormal, no need to normalize)
   vec3 wN = mul(vec4(N, 0.0), mView).xyz;
   #ifdef BAKE_UV
      // Redirect the irradiance lookup toward the least occluded direction.
      BRANCH if (dot(bentW, bentW) > 0.5)
         wN = bentW;
   #endif
   const vec3 env = texNoLod(tex_diffuse_env, ray_to_equirectangular_uv(wN)).xyz;
   return albedo * kd * (env * fenvEmissionScale_TexWidth.x + cAmbient_LightRange.xyz) * ao;
}

// Specular weight W from the split-sum approximation with Fdez-Aguera multiscattering compensation
// and Lagarde's specular occlusion. Also evaluates the envmap specular lobe.
#ifdef STEREO
vec3 pbr_specular_weight(const vec3 N, const vec3 V, const vec3 F0, const float roughness, const float ao, const float v_eye, out vec3 envSpec, out vec3 energyW, out vec3 coatW, out vec3 coatEnvSpec, out vec3 coatEnergyW)
#else
vec3 pbr_specular_weight(const vec3 N, const vec3 V, const vec3 F0, const float roughness, const float ao, out vec3 envSpec, out vec3 energyW, out vec3 coatW, out vec3 coatEnvSpec, out vec3 coatEnergyW)
#endif
{
   const float NdotV = saturate(dot(N, V));
   const vec2 dfg = texture2DLod(tex_pbr_dfg, vec2(NdotV, roughness), 0.0).xy;
   // Energy aware Fresnel at grazing (Filament): dark metals do not reach white at 90 degrees, the LUT bias scales linearly
   const float f90 = saturate(dot(F0, vec3_splat(16.5)));
   const vec3 Fss = F0 * dfg.x + vec3_splat(f90) * dfg.y;
   // Fdez-Aguera multiscattering compensation
   const float Ess = dfg.x + dfg.y;
   const float Ems = 1.0 - Ess;
   const vec3 Favg = F0 + (vec3_splat(f90) - F0) * (1.0 / 21.0);
   const vec3 Fms = Ems * Fss * Favg / (vec3_splat(1.0) - Ems * Favg); // carries the Ems factor of the canonical composition FssEss + FmsEms
   // Lagarde's specular occlusion
   const float SO = saturate(pow(NdotV + ao, exp2(-16.0 * roughness - 1.0)) - 1.0 + ao);
   const vec3 R = mul(vec4(reflect(-V, N), 0.0), mView).xyz; // trafo back to world (orthonormal, no renormalize needed)
   const float lod = roughness * log2(fenvEmissionScale_TexWidth.y);
   envSpec = texture2DLod(tex_pbr_env, ray_to_equirectangular_uv(R), lod).xyz * fenvEmissionScale_TexWidth.x;
   energyW = Fss + Fms; // Unoccluded specular energy: the diffuse energy allocation must not grow with occlusion
   // Dielectric clearcoat lobe (F0 0.04): same split-sum structure with its own roughness LOD. The multiscatter
   // compensation of the thin coat is negligible at this reflectance and the coat is not tinted, so the lobe is achromatic.
   coatW = vec3_splat(0.0);
   coatEnvSpec = vec3_splat(0.0);
   coatEnergyW = vec3_splat(0.0);
   BRANCH if (pbrCcAmount > 0.0)
   {
      const vec2 dfgCC = texture2DLod(tex_pbr_dfg, vec2(NdotV, pbrCcRoughness), 0.0).xy;
      const float FssCC = 0.04 * dfgCC.x + dfgCC.y;
      const float EssCC = dfgCC.x + dfgCC.y;
      const float EmsCC = 1.0 - EssCC;
      const float FavgCC = 0.04 + 0.96 * (1.0 / 21.0);
      const float FmsCC = EmsCC * FssCC * FavgCC / (1.0 - EmsCC * FavgCC);
      const float SOCC = saturate(pow(NdotV + ao, exp2(-16.0 * pbrCcRoughness - 1.0)) - 1.0 + ao);
      const float lodCC = pbrCcRoughness * log2(fenvEmissionScale_TexWidth.y);
      coatEnvSpec = texture2DLod(tex_pbr_env, ray_to_equirectangular_uv(R), lodCC).xyz * fenvEmissionScale_TexWidth.x;
      coatW = vec3_splat(pbrCcAmount * (FssCC + FmsCC) * SOCC);
      coatEnergyW = vec3_splat(pbrCcAmount * (FssCC + FmsCC));
   }
   return (Fss + Fms) * SO;
}

// Forward+ clustered direct lighting. The CPU builds a world-space XY grid over the table bounds each
// frame and packs it into tex_pbr_lights (RGBA32F, 256 texels wide, texel fetch):
// [0,768)    light records, 3 texels each: (pos.xyz, range), (radiance.rgb, bake light id + 1), then (emitter radius, ball shadow mask)
// [768,1792) grid cells: (start, count) into the index list
// [1792,+)   light index list
// World-space evaluation (v_tablePos): view independent, a single grid serves both stereo eyes.
vec4 pbr_light_texel(const int idx)
{
   return texelFetch(tex_pbr_lights, ivec2(idx & 255, idx >> 8), 0);
}

#ifdef BAKE_UV
// Baked visibility of one clustered light at this receiver fragment. The corner texels are matched
// independently because their four slots are unrelated; only the matched visibilities are interpolated.
vec3 pbr_baked_light_visibility(const float packedLightId, const vec2 weight,
   const ivec2 c00, const ivec2 c10, const ivec2 c01, const ivec2 c11,
   const vec4 ids00, const vec4 ids10, const vec4 ids01, const vec4 ids11)
{
   vec3 result = vec3_splat(1.0);
   BRANCH if (packedLightId >= 0.5)
      result = bake_direct_filtered_visibility(packedLightId, weight, c00, c10, c01, c11, ids00, ids10, ids01, ids11);
   return result;
}
#endif

// Returns the diffuse and transmitted direct light; specular reflection is accumulated apart in specOut, since a
// see-through part reflects it whatever its coverage (like the indirect specular, it is not modulated by alpha)
vec3 pbr_direct_light(const vec3 wN, const vec3 wNg, const vec3 wV, const vec3 wPos, const vec3 diffuse, const vec3 F0, const float roughness, const float alpha, const float transmission,
   const vec2 bakeLightWeight, const ivec2 bakeLightC00, const ivec2 bakeLightC10, const ivec2 bakeLightC01, const ivec2 bakeLightC11,
   const vec4 bakeLightIds00, const vec4 bakeLightIds10, const vec4 bakeLightIds01, const vec4 bakeLightIds11, out vec3 specOut)
{
   specOut = vec3_splat(0.0);
   const vec2 cellf = clamp((wPos.xy - pbrLightGrid.xy) * pbrLightGrid.z, vec2_splat(0.0),
      vec2(pbrLightGrid.w - 1.0, pbrLightGrid2.x - 1.0));
   const vec4 cell = pbr_light_texel(768 + int(cellf.y) * int(pbrLightGrid.w) + int(cellf.x));
   const int start = int(cell.x);
   const int count = min(int(cell.y), 16);
   const float a = roughness * roughness;
   const float a2 = a * a;
   const float NdotV = saturate(dot(wN, wV));
   const float f90 = saturate(dot(F0, vec3_splat(16.5)));
   // Direct multiscattering compensation (Kulla-Conty/Turquin view-independent renormalization): the
   // single-scatter GGX lobe only returns Ess of the incoming energy, the rest is multiple microfacet
   // bouncing that the BRDF must hand back to stay energy conserving, coherently with the IBL path.
   // At F0 = 1 the compensation renormalizes the lobe to its full directional albedo; dielectrics are unaffected.
   const vec2 dfgV = texture2DLod(tex_pbr_dfg, vec2(NdotV, roughness), 0.0).xy;
   const float EssV = max(dfgV.x + dfgV.y, 1e-4);
   const vec3 msComp = vec3_splat(1.0) + F0 * vec3_splat(1.0 / EssV - 1.0);
   vec3 acc = vec3_splat(0.0);
   for (int i = 0; i < count; i++)
   {
      const int li = int(pbr_light_texel(1792 + start + i).x);
      const vec4 lPos = pbr_light_texel(li * 3);
      const vec4 lRad = pbr_light_texel(li * 3 + 1);
      const vec4 lShape = pbr_light_texel(li * 3 + 2);
      const vec3 lCol = lRad.rgb;
      const vec3 dl = lPos.xyz - wPos;
      const float dist2 = dot(dl, dl);
      // Windowed inverse square attenuation: (1 - (d/r)^4)^2 / d^2 gives a smooth cutoff at the light range
      const float rangeRatio = dist2 / (lPos.w * lPos.w);
      const float x = saturate(1.0 - rangeRatio * rangeRatio);
      if (x <= 0.0)
         continue;
      const vec3 l = dl * inversesqrt(dist2);
      // Thin surface translucency (printed plastics): a light behind the surface transmits through it, see below
      const float NdotLraw = dot(wN, l);
      const float NdotL = saturate(NdotLraw);
      // Diffuse transmission/absorption uses the center direction. Specular reflection instead uses Karis'
      // representative point on the spherical emitter: the point closest to the surface reflection ray.
      // This preserves the authored emitter size instead of collapsing every bulb to a circular point highlight.
      const vec3 hDiffuse = normalize(l + wV);
      const float VdotHDiffuse = saturate(dot(wV, hDiffuse));
      const vec3 FDiffuse = F0 + (vec3_splat(f90) - F0) * pow(1.0 - VdotHDiffuse, 5.0);
      const vec3 R = reflect(-wV, wN);
      const vec3 centerToRay = dot(dl, R) * R - dl;
      const float closestScale = saturate(lShape.x / max(length(centerToRay), 1e-5));
      const vec3 closestPoint = dl + centerToRay * closestScale;
      const float distSpec2 = max(dot(closestPoint, closestPoint), 1e-8);
      const vec3 lSpec = closestPoint * inversesqrt(distSpec2);
      const float NdotLSpecRaw = dot(wN, lSpec);
      const float NdotLSpec = saturate(NdotLSpecRaw);
      // A finite emitter can contribute specularly even when its center is below the shading horizon.
      if (NdotLraw <= 0.0 && transmission <= 0.0 && NdotLSpecRaw <= 0.0)
         continue;
      // The geometric normal wNg (no normal map) decides the side of the surface a light is on. An opaque surface
      // without transmission gets no diffuse light from behind it, however the shading normal leans (faded over ~3 deg
      // so no terminator seam shows). See-through and transmissive surfaces keep the light from behind.
      const float gNdotLraw = dot(wNg, l);
      const float gFade = transmission > 0.0 || alpha < 1.0 ? 1.0 : saturate(gNdotLraw * 20.0);
      const vec3 h = normalize(lSpec + wV);
      const float NdotH = saturate(dot(wN, h));
      const float VdotH = saturate(dot(wV, h));
      // GGX D + Schlick F + height-correlated Smith visibility (already includes the 1/(4 NdotL NdotV) term).
      // The representative point itself reshapes the highlight, so the material distribution keeps its original
      // width. Moving the light origin increases the covered solid angle; compensate with Unreal's spherical-area
      // energy normalization (a2 / widenedA2) instead of making the material itself rougher.
      const float sinAlpha = saturate(lShape.x * inversesqrt(distSpec2) * (1.0 - a));
      const float widenedA2 = a2 + 0.25 * sinAlpha * (3.0 * a + sinAlpha) / (VdotH + 0.001);
      const float sphereEnergy = a2 / max(widenedA2, 1e-6);
      const float denom = NdotH * NdotH * (a2 - 1.0) + 1.0;
      const float D = sphereEnergy * a2 / (PI * denom * denom);
      const vec3 F = F0 + (vec3_splat(f90) - F0) * pow(1.0 - VdotH, 5.0);
      const float gv = NdotLSpec * sqrt(NdotV * NdotV * (1.0 - a2) + a2);
      const float gl = NdotV * sqrt(NdotLSpec * NdotLSpec * (1.0 - a2) + a2);
      const float G = 0.5 / max(gv + gl, 1e-6);
      vec3 bakedVisibility = vec3_splat(1.0);
      #ifdef BAKE_UV
         bakedVisibility = pbr_baked_light_visibility(lRad.a, bakeLightWeight, bakeLightC00, bakeLightC10, bakeLightC01, bakeLightC11, bakeLightIds00, bakeLightIds10, bakeLightIds01, bakeLightIds11);
      #endif
      vec3 light = lCol * (x * x / dist2) * bakedVisibility;
      // Analytic ball shadows, culled per light on the CPU (lShape.y bitmask): only balls that can shadow
      // a surface inside this light's range are tested. Penumbra width derives from the emitter radius.
      BRANCH if (lShape.y > 0.5)
         light *= get_light_ball_shadow_masked(lPos.xyz, -dl, sqrt(dist2), lShape.x, lShape.y);
      // A partly visible emitter must not be culled merely because its center sits below the geometric horizon.
      const float gNdotLSpecRaw = dot(wNg, lSpec);
      const float gFadeSpec = transmission > 0.0 || alpha < 1.0 ? 1.0 : saturate(gNdotLSpecRaw * 20.0);
      const vec3 spec = msComp * gFadeSpec * D * F * G * light * NdotLSpec * step(0.0, NdotLSpecRaw);
      // Dielectric clearcoat lobe on the same surface geometry: a second GGX evaluation at the coat roughness,
      // F0 fixed at 0.04. The base layer is attenuated by the coat Fresnel (the light transmits through the coat),
      // keeping the sum energy conserving instead of adding the lobe on top. Multiscatter compensation is negligible
      // at this reflectance and the coat is not tinted. The lobe is not widened by the specular AA variance: the coat
      // surface is smooth even where the printed substrate underneath is detailed.
      vec3 baseAtten = vec3_splat(1.0);
      vec3 coatSpec = vec3_splat(0.0);
      BRANCH if (pbrCcAmount > 0.0)
      {
         const float accA = pbrCcRoughness * pbrCcRoughness;
         const float accA2 = accA * accA;
         const float ccWiden = accA2 + 0.25 * sinAlpha * (3.0 * accA + sinAlpha) / (VdotH + 0.001);
         const float ccSphereEnergy = accA2 / max(ccWiden, 1e-6);
         const float ccDenom = NdotH * NdotH * (accA2 - 1.0) + 1.0;
         const float Dcc = ccSphereEnergy * accA2 / (PI * ccDenom * ccDenom);
         const float Fcc = 0.04 + 0.96 * pow(1.0 - VdotH, 5.0);
         const float gvc = NdotLSpec * sqrt(NdotV * NdotV * (1.0 - accA2) + accA2);
         const float glc = NdotV * sqrt(NdotLSpec * NdotLSpec * (1.0 - accA2) + accA2);
         const float Gcc = 0.5 / max(gvc + glc, 1e-6);
         coatSpec = vec3_splat(pbrCcAmount) * gFadeSpec * Dcc * vec3_splat(Fcc) * Gcc * light * NdotLSpec * step(0.0, NdotLSpecRaw);
         baseAtten = vec3_splat(1.0 - pbrCcAmount * Fcc);
      }
      // Thin surface translucency: the transmitted fraction of the light arriving on the far side leaves this side
      // diffusely, filtered by the surface colour (printed ink: dark ink passes little, white flood glows). Light ink
      // scatters wider through a wrapped lobe. Clear plastics additionally show a view-dependent transmission cone
      // toward the light (the bulb seen through the sheet), widening as roughness frosts the surface.
      float transmitted = 0.0;
      BRANCH if (NdotLraw < 0.0)
      {
         const float wrap = 0.4 * dot(diffuse, vec3(0.2126, 0.7152, 0.0722));
         const vec3 l2 = normalize(-l + wN * 0.5);
         const float lobe = pow(saturate(dot(wV, l2)), exp2(mix(12.0, 2.0, roughness)));
         transmitted = transmission * saturate((wrap - NdotLraw) / (1.0 + wrap) + lobe * (1.0 - roughness));
      }
      acc += baseAtten * gFade * (diffuse * ((vec3_splat(1.0) - FDiffuse) * NdotL + transmitted) * (1.0 / PI)) * light;
      specOut += baseAtten * spec + coatSpec;
   }
   return acc;
}

#if !defined(AT) && !defined(CLIP)
EARLY_DEPTH_STENCIL
#endif
void main() {
   #ifdef CLIP
   if (v_clipDistance < 0.0)
      discard;
   #endif

   // Base color & coverage
   #ifdef TEX
      vec4 pixel;
      if (noMipMaps)
         pixel = texNoLod(tex_base_color, v_texcoord0);
      else
         pixel = texture2D(tex_base_color, v_texcoord0);
      #ifdef AT
         if (pixel.a <= alphaTestValue.x)
            discard; //stop the pixel shader if alpha test should reject pixel
      #endif
      const vec4 base = pixel * cBase_Alpha;
   #else
      const vec4 base = cBase_Alpha;
   #endif

   // Occlusion / roughness / metallic
   // The ORM map's alpha masks the thin surface transmission (1 = the material's, 0 = none): a printed plastic with a
   // backing passes light only through its unbacked windows (like glTF KHR_materials_transmission's mask)
   vec4 orm = vec4(1.0, 1.0, 1.0, 1.0);
   BRANCH if (hasORMMap)
   {
      if (noMipMaps)
         orm = texNoLod(tex_pbr_orm, v_texcoord0);
      else
         orm = texture2D(tex_pbr_orm, v_texcoord0);
   }
   const float metallic = saturate(orm.z * pbrMetallicFactor);
   float roughness = clamp(orm.y * pbrRoughnessFactor, 0.045, 1.0);
   float occlusion = saturate(orm.x * pbrOcclusionFactor);
   const float transmission = pbrTransmission * orm.w;
   #ifdef BAKE_UV
      // Baked environment occlusion and bent normal of the receiver. Transparent receivers are baked like
      // any other part. Faces of a baked part left out of the bake (outside the playfield volume) carry a
      // negative sentinel bake UV: they render without any bake data, with a zero bent weight and unit
      // occlusion, instead of sampling an unrelated atlas texel.
      vec3 bentW = vec3_splat(0.0);
      BRANCH if (u_bakeParams.w != 0.0 && v_bakeUV.x >= 0.0)
      {
         const vec4 bakeData = texNoLod(tex_pbr_bake_atlas, v_bakeUV);
         occlusion *= bakeData.a;
         bentW = normalize(mul(u_bakeNormalMatrix, vec4(normalize(bakeData.rgb * 2.0 - vec3_splat(1.0)), 0.0)).xyz);
      }
   #endif

   // Shading normal (the normal map may be bound on untextured PBR materials too, hence not guarded by TEX)
   const vec3 V = -normalize(v_worldPos);
   vec3 N = normalize(v_normal);
   float normalMapLen = 1.0;
   BRANCH if (doNormalMapping)
      N = pbr_normal_map(N, v_worldPos, v_texcoord0, normalMapLen);
   // Flip normal in case of backside lighting (same as legacy shading)
   if (dot(N, V) < 0.0)
      N = -N;

   // Specular anti-aliasing: normals varying inside the pixel footprint (a minified high-frequency normal
   // map, but also geometric curvature) integrate a distribution of microfacet directions whose aggregate
   // response is a widened lobe, not one sharp highlight per pixel. Shading with a single sampled normal
   // instead aliases into per-pixel glitter. Two complementary variance estimators are combined in GGX
   // alpha space (Toksvig-style widening): the shortening of the filtered normal map sample measures the
   // texture normal distribution integrated over the footprint whatever the texel/pixel ratio, while the
   // screen-space derivatives of the shading normal capture geometric curvature and unaveraged detail
   // (Kaplanyan/Filament-style geometric specular AA).
   const vec3 dNx = dFdx(N);
   const vec3 dNy = dFdy(N);
   // Variance budget, reviewed in step 7 of the renderer plan: the texture estimator cannot separate the
   // within-texel storage shortening of unnormalized normal maps from the filtering variance without a
   // texture size the shader does not have, so the magnification overestimate of such content is bounded
   // by capping the total added variance instead (0.25 in alpha2 space widens a mirror to at most roughness
   // 0.5, far beyond any plausible footprint variance). pbrSpecAAVarianceScale is the authoring-free
   // diagnostic/quality knob of the combined estimator.
   const float texVariance = max(1.0 - normalMapLen, 0.0);
   const float geoVariance = 0.15 * (dot(dNx, dNx) + dot(dNy, dNy));
   const float addedVariance = min((texVariance + geoVariance) * pbrSpecAAVarianceScale, 0.25);
   const float alpha2 = roughness * roughness;
   const float widenedAlpha = sqrt(alpha2 * alpha2 + addedVariance);
   roughness = clamp(sqrt(widenedAlpha), 0.045, 1.0);
   // Geometric normal (no normal map), facing the viewer: it tells which side of the surface a direct light is on
   vec3 Ng = normalize(v_normal);
   if (dot(Ng, V) < 0.0)
      Ng = -Ng;

   const float alpha = base.a * staticColor_Alpha.a;
   const vec3 albedo = base.rgb;
   const vec3 F0 = mix(vec3_splat(0.04), albedo, metallic);
   const vec3 diffuse = albedo * (1.0 - metallic);
   // Diagnostic shading term isolation bits (pbrShadingMask): conformance harness evaluation modes, all set in production
   float pbrMaskBits = pbrShadingMask;
   const float maskEmission = step(16.0, pbrMaskBits); pbrMaskBits -= maskEmission * 16.0;
   const float maskIBLSpec  = step(8.0, pbrMaskBits);  pbrMaskBits -= maskIBLSpec * 8.0;
   const float maskIBLDiff  = step(4.0, pbrMaskBits);  pbrMaskBits -= maskIBLDiff * 4.0;
   const float maskDirSpec  = step(2.0, pbrMaskBits);  pbrMaskBits -= maskDirSpec * 2.0;
   const float maskDirDiff  = step(1.0, pbrMaskBits);

   // Indirect specular weight and envmap radiance
   vec3 envSpec;
   vec3 specEnergyW = vec3_splat(0.0);
   vec3 coatW = vec3_splat(0.0);
   vec3 coatEnvSpec = vec3_splat(0.0);
   vec3 coatEnergyW = vec3_splat(0.0);
   #ifdef STEREO
      const vec3 W = pbr_specular_weight(N, V, F0, roughness, occlusion, v_eye, envSpec, specEnergyW, coatW, coatEnvSpec, coatEnergyW);
   #else
      const vec3 W = pbr_specular_weight(N, V, F0, roughness, occlusion, envSpec, specEnergyW, coatW, coatEnvSpec, coatEnergyW);
   #endif
   vec3 color = vec3_splat(0.0);
   vec3 spec = vec3_splat(0.0);
   vec3 directSpec = vec3_splat(0.0);
   vec3 indirectSpecW = vec3_splat(0.0);

   if (fDisableLighting_top_below.x != 0.0)
   { // Lighting disabled: fully emissive backward compatible behavior (unlit, twice the albedo)
      color += 2.0 * albedo;
   }
   else
   {
      const vec3 kd = saturate(vec3_splat(1.0) - specEnergyW);
      const vec3 wN = mul(vec4(N, 0.0), mView).xyz; // trafo back to world (orthonormal, no renormalize needed)
      const vec3 wNg = mul(vec4(Ng, 0.0), mView).xyz;
      // Analytic occlusion of the environment by the balls: exact horizon-clipped cap occlusion for
      // diffuse, smoothstep cone-cone visibility against the reflection direction for specular, the
      // lobe growing with roughness. The geometric normal sets the horizon plane.
      const vec3 wR = mul(vec4(reflect(-V, N), 0.0), mView).xyz;
      const vec2 ballEnv = get_ball_env_occlusion(v_tablePos, wNg, wR, roughness * (PI * 0.25));
      // Energy conserving coat layering: the base layer only receives the energy the coat does not reflect
      const vec3 coatAtten = saturate(vec3_splat(1.0) - coatEnergyW);
      #ifdef STEREO
         color += maskIBLDiff * coatAtten * pbr_indirect_diffuse(N, diffuse, kd, occlusion, v_eye PBR_BENT_ARG) * ballEnv.x;
      #else
         color += maskIBLDiff * coatAtten * pbr_indirect_diffuse(N, diffuse, kd, occlusion PBR_BENT_ARG) * ballEnv.x;
      #endif
      // Opaque parts: when the HiZ reflection chain is active, the indirect specular is deferred to its resolve,
      // which evaluates the same split sum weighting against the chained radiance (local reflections, with the
      // environment as the final fallback). Transparent parts are not in the chain (no depth prepass coverage)
      // and keep their in-shader environment specular.
      // The chained content includes the balls, so their occlusion of the mirror specular is already geometric:
      // a reflection direction crossing a ball terminates on the ball surface and returns its shaded radiance.
      // Applying the analytic ball occlusion to the chain weight would subtract the environment energy a second
      // time at exactly the spot where the ball's own reflection replaces it, punching a dark blob around every
      // reflected ball. The analytic specular occlusion therefore only remains on the paths the chain does not
      // cover: the in-shader environment specular of transparents and chain-inactive pixels, and the clearcoat
      // layer (which never evaluates local reflections).
      indirectSpecW = maskIBLSpec * W * coatAtten;
      #ifdef TRANSPARENT
         spec = maskIBLSpec * W * coatAtten * envSpec * ballEnv.y;
      #else
         if (fenvEmissionScale_TexWidth.z == 0.0)
            spec = maskIBLSpec * W * coatAtten * envSpec * ballEnv.y;
      #endif

      // The clearcoat environment reflection is always evaluated in-shader: the reflection chain resolve only
      // re-evaluates the base layer (documented approximation: the coat does not reflect local scene geometry).
      spec += maskIBLSpec * coatW * coatEnvSpec * ballEnv.y;
      // Forward+ clustered direct lighting (world space: the light grid is built over the table XY plane)
      BRANCH if (pbrLightGrid2.y > 0.0)
      {
         const vec3 wV = normalize(cCameraPosWorld - v_tablePos);
         vec2 bakeLightWeight = vec2_splat(0.0);
         ivec2 bakeLightC00 = ivec2(0, 0);
         ivec2 bakeLightC10 = ivec2(0, 0);
         ivec2 bakeLightC01 = ivec2(0, 0);
         ivec2 bakeLightC11 = ivec2(0, 0);
         vec4 bakeLightIds00 = vec4(0.0, 0.0, 0.0, 0.0);
         vec4 bakeLightIds10 = vec4(0.0, 0.0, 0.0, 0.0);
         vec4 bakeLightIds01 = vec4(0.0, 0.0, 0.0, 0.0);
         vec4 bakeLightIds11 = vec4(0.0, 0.0, 0.0, 0.0);
         #ifdef BAKE_UV
            BRANCH if (u_bakeLightParams.y != 0.0 && v_bakeUV.x >= 0.0)
               bake_direct_fetch_indices(v_bakeUV, u_bakeLightParams.zw, bakeLightWeight,
                  bakeLightC00, bakeLightC10, bakeLightC01, bakeLightC11,
                  bakeLightIds00, bakeLightIds10, bakeLightIds01, bakeLightIds11);
         #endif
         color += maskDirDiff * pbr_direct_light(wN, wNg, wV, v_tablePos, diffuse, F0, roughness, alpha, transmission,
            bakeLightWeight, bakeLightC00, bakeLightC10, bakeLightC01, bakeLightC11,
            bakeLightIds00, bakeLightIds10, bakeLightIds01, bakeLightIds11, directSpec);
      }
   }

   BRANCH if (lightCenter_doShadow.w != 0.)
   {
      const vec3 light_dir = v_tablePos.xyz - lightCenter_doShadow.xyz;
      const float light_dist = length(light_dir);
      const float ballShadow = get_light_ball_shadow(lightCenter_doShadow.xyz, light_dir, light_dist);
      color.rgb *= ballShadow;
      directSpec *= ballShadow;
   }
   #ifdef TRANSPARENT
      spec += maskDirSpec * directSpec; // reflects at full strength on a see-through part, like the indirect specular
   #else
      color += maskDirSpec * directSpec;
   #endif

   // Emission
   vec3 emission = pbrEmission.rgb * pbrEmission.w;
   BRANCH if (hasEmissionMap)
   {
      if (noMipMaps)
         emission *= texNoLod(tex_pbr_emission, v_texcoord0).rgb;
      else
         emission *= texture2D(tex_pbr_emission, v_texcoord0).rgb;
   }
   color += maskEmission * emission;

   color *= staticColor_Alpha.rgb;
   spec *= staticColor_Alpha.rgb;

   #ifdef TRANSPARENT
      // Premultiplied output (used with ONE/INVSRC_ALPHA blending): diffuse & emission are modulated
      // by coverage while the specular contribution stays unmodulated (reflects even on thin glass)
      gl_FragData[0] = vec4(color.rgb * alpha + spec, alpha);
   #else
      gl_FragData[0] = vec4(color.rgb + spec, alpha);
   #endif

   // Indirect specular sideband, consumed by the HiZ reflection chain resolve to evaluate the split sum
   // indirect specular of the pixel (the chain is the single owner of the indirect specular lobe: local
   // planar/screen reflections where available, environment lighting as the fallback). Transparent parts
   // are not covered by the chain (they are excluded from the depth prepass) and write a null weight.
   #ifdef TRANSPARENT
      gl_FragData[1] = vec4_splat(0.0);
   #else
      gl_FragData[1] = vec4(indirectSpecW, roughness);
   #endif
}
