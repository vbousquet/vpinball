// license:GPLv3+

// Screen space reflection march, at half resolution, 1 deterministic ray per pixel: for each pixel
// with a reflective surface (strength from the depth prepass attribute attachment), the mirror
// reflection direction is marched against the HiZ min depth pyramid built from the depth prepass.
// The hit color is read from the roughness prefiltered color pyramid at the mip matching the lobe
// footprint (screen space cone tracing: the lobe integration is performed by the prefiltering, not
// by stochastic sampling, so the per frame output is noise free by construction). Visibility is
// continuous: hit validation is a smooth weight instead of a binary test, and uncovered rays fall
// back to the blurred scene content at the ray end instead of black, so the output is a continuous
// function of the screen position (binary hit/miss converges to an aliased hit rate field, the moire
// that plagued the stochastic variant). The output is the reflection radiance, temporally stabilized
// in a later pass.

#ifdef STEREO
$input v_texcoord0, v_eye
#else
$input v_texcoord0
#endif

#include "common.sh"

uniform vec4 w_h_height; // xy = inverse full resolution size (the march output is half resolution)
uniform vec4 u_ssrHizParams; // x = max ray distance (view units), y = depth thickness, z = unused (was the jitter frame index), w = HiZ mip count - 1
uniform vec4 u_ssrHizScreen; // xy = full resolution size, zw = half resolution size

SAMPLER2DSTEREO(tex_depth,      4);  // Depth prepass depth attachment
SAMPLER2DSTEREO(tex_normals,    6);  // Depth prepass color attachment: xy = shaded normal, zw = motion vector
SAMPLER2DSTEREO(tex_ssr_attrib, 11); // Depth prepass attribute attachment: x = roughness, y = reflection strength
SAMPLER2DSTEREO(tex_ssr_hiz,    12); // HiZ min depth pyramid
SAMPLER2DSTEREO(tex_ssr_color,  13); // Roughness prefiltered lit scene color pyramid
SAMPLER2DSTEREO(tex_ssr_probe,  10); // Playfield reflection probe mip chain (primary content of the playfield plane reflections)
SAMPLER2D(tex_pbr_env,              5); // GGX convolved environment chain (PBR split-sum fallback, replacing the legacy chain for PBR parts)
SAMPLER2D(tex_ssr_ppr,          15); // Pixel-projected reflection payload tables (4 planes x eyes, packed in a 2d grid)
SAMPLER2DSTEREO(tex_ssr_sideband, 8); // Specular sideband of the main shading pass (per pixel roughness of the PBR parts)

uniform vec4 u_ssrProbeParams; // x = active probe count, y = reflection sources debug visualization flag
uniform vec4 u_ssrProbePlanes[4]; // world space reflection plane of the probes (xyz = normal, w = plane offset: dot(n, x) + w = 0)
uniform vec4 fenvEmissionScale_TexWidth; // x = environment emission scale, y = environment map height
uniform vec4 u_pprParams; // x = table width, y = table height, z = plane distance tolerance, w = glass height
#ifdef STEREO
   uniform mat4 u_pprMatViewInv[2];
   #define mPprViewInv u_pprMatViewInv[int(round(v_eye))]
#else
   uniform mat4 u_pprMatViewInv;
   #define mPprViewInv u_pprMatViewInv
#endif

#include "ssr_hiz_common.sh"

// Identify the exact planar reflector a pixel's surface belongs to, if any: the playfield plane
// (z = 0) or one of the 3 side walls rising from the playfield to the glass (x = 0, x = table width,
// y = 0). The surface must lie close to the plane, mostly aligned with it, and inside its rectangle.
// Returns the plane index (0 = playfield, 1 = left, 2 = right, 3 = far wall) or -1.
int pprReflectorPlane(const vec3 posW, const vec3 normalW)
{
   const float tableW = u_pprParams.x;
   const float tableH = u_pprParams.y;
   const float distTol = u_pprParams.z;
   const float glassH = u_pprParams.w;
   const float cosTol = 0.9; // The planar mirror is exact only for surfaces parallel to the plane
   if ((normalW.z > cosTol) && (abs(posW.z) < distTol) && (posW.x >= 0.0) && (posW.x <= tableW) && (posW.y >= 0.0) && (posW.y <= tableH))
      return 0;
   if ((normalW.x > cosTol) && (abs(posW.x) < distTol) && (posW.y >= 0.0) && (posW.y <= tableH) && (posW.z >= 0.0) && (posW.z <= glassH))
      return 1;
   if ((normalW.x < -cosTol) && (abs(posW.x - tableW) < distTol) && (posW.y >= 0.0) && (posW.y <= tableH) && (posW.z >= 0.0) && (posW.z <= glassH))
      return 2;
   if ((normalW.y > cosTol) && (abs(posW.y) < distTol) && (posW.x >= 0.0) && (posW.x <= tableW) && (posW.z >= 0.0) && (posW.z <= glassH))
      return 3;
   return -1;
}


void main()
{
   // This pass is run at half resolution: sample the full resolution inputs at the same uv
   const vec2 u = v_texcoord0;

   const float depth0 = texStereoNoLod(tex_depth, u).x;
   const vec2 nxy = texStereoNoLod(tex_normals, u).xy;
   vec3 N = ssrDecodeNormal(nxy);
   const vec3 posV = ssrDepthToViewPos(u, depth0 SSR_EYE_ARG);
   const vec3 V = -normalize(posV); // toward the viewer (view space, camera at origin looking down -z or +z?)
   // The prepass normals are stored sign ambiguous: they are flipped to positive z before storage so
   // that z can be reconstructed from xy, but z positive is not viewer facing for the near horizontal
   // normals of vertical surfaces (typ. the side walls), whose z sign depends on the camera pitch
   // instead. The decode thus recovers the true normal or its exact negation, which is harmless for
   // the reflection direction (invariant under normal negation) but corrupts everything consuming the
   // orientation: a backface early out firing spuriously, the self intersection origin bias going
   // into the surface, and the planar reflector test reporting the wrong wall. Since a visible surface
   // always faces the viewer, the orientation is recovered by flipping toward him
   if (dot(N, V) < 0.0)
      N = -N;
   // Curvature of the receiver surface in radians of normal rotation per half resolution pixel, from
   // the screen space derivatives of the oriented normal. Computed ahead of the exits below so that
   // all the lanes of a quad execute the derivative instructions (undefined otherwise). The mirror
   // reflection direction rotates at up to twice the normal rate: curved surfaces can not mirror
   // sharply in screen space, their reflection direction field is high frequency and per pixel rays
   // diverge toward unrelated content, the aliasing of which is the curved surface moire. Widening
   // the lobe by this spread integrates the content instead of aliasing it: the screen space form of
   // specular antialiasing (normal variance lobe widening)
   const vec3 dNx = dFdx(N);
   const vec3 dNy = dFdy(N);
   const float curvature = sqrt(dot(dNx, dNx) + dot(dNy, dNy));

   if ((depth0 == 1.0) || (depth0 == 0.0)) // Sky or ancillary window: no reflection receiver
   {
      gl_FragColor = vec4(0.0, 0.0, 0.0, 0.0);
      return;
   }

   const vec4 attrib = texStereoNoLod(tex_ssr_attrib, u);
   const float strength = attrib.y;
   // PBR shaded parts (prepass attribute z): the reflection chain owns their indirect specular lobe (the
   // in-shader environment specular being deferred to the resolve), so they are always traced, whatever
   // the legacy additive strength authoring. Their roughness is the per pixel one of the specular
   // sideband, the prepass attribute only carrying the material uniform
   const bool isPbr = attrib.z > 0.5;
   if (!isPbr && (strength < 0.005))
   {
      // Debug: white = the pixel is not reflection processed at all (no authored reflection strength)
      gl_FragColor = u_ssrProbeParams.y > 0.5 ? vec4(0.7, 0.7, 0.7, 1.0) : vec4(0.0, 0.0, 0.0, 0.0);
      return;
   }
   const float roughness = isPbr ? max(texStereoNoLod(tex_ssr_sideband, u).a, 0.045) : attrib.x;

   // Deterministic mirror direction: the lobe integration is performed by the roughness prefiltered
   // color pyramid (sampled at the lobe footprint below), not by jittered stochastic sampling. The
   // perceptual roughness floor still applies to the mip selection: perfect mirrors can not be
   // represented in screen space since the mirror direction field of curved surfaces is high frequency,
   // and the prefiltered mips integrate it away, as the legacy probe blur did. Note that a deterministic
   // direction alone converged to the binary hit rate field in an earlier experiment: it is the
   // continuous visibility below (smooth validation, fallback radiance instead of black misses) that
   // makes it viable, following the industry standard screen space cone tracing model.
   const float clampedRoughness = max(roughness, 0.12);
   const float roughAperture = 2.0 * clampedRoughness * clampedRoughness;
   const float curvAperture = 2.0 * curvature; // the mirror reflection direction rotation rate for a rotating normal
   const float aperture = sqrt(roughAperture * roughAperture + curvAperture * curvAperture);

   // Exact planar reflections (pixel-projected): when the receiver surface lies on one of the 4 planar
   // reflectors of the playfield (the playfield plane itself or one of the 3 side walls rising to the
   // glass), the mirrored scene pixels scattered by the compute passes give the exact reflected content,
   // free of any marching artifact. The exact gather is not performed here but at full resolution in
   // the resolve pass: the exact content is noise free by construction (no marching, no hit validation,
   // a constant mirror direction field per plane), so the half resolution representation, the denoise
   // spreading and the temporal accumulation of this chain can only degrade it. Covered pixels thus
   // leave the chain empty handed, the resolve gathering them exactly instead; pixels the entry table
   // does not cover (holes larger than the dilation, or content outside of the frame) fall through to
   // the HiZ march below as before. In debug mode the coverage is still reported here, the visualization
   // flowing through the chain as the reflection sources display
   int pprPlane = -1;
   const vec3 posW = mul(mPprViewInv, vec4(posV, 1.0)).xyz;
   const vec3 normalW = mul(mPprViewInv, vec4(N, 0.0)).xyz; // Rotation only (rigid transform)
   {
      pprPlane = pprReflectorPlane(posW, normalW);
      // Receivers on the projection plane of a reflection probe leave the chain empty handed like the
      // pixel-projected ones: the probe is the primary provider of its plane, gathered exactly in the
      // resolve pass (its mirrored render shares the receiver view projection and covers off screen content)
      const int nProbes = int(u_ssrProbeParams.x + 0.5);
      const float probeDistTol = u_pprParams.z;
      bool onProbePlane = false;
      UNROLL for (int probeI = 0; probeI < 4; probeI++)
      {
         if (probeI < nProbes)
         {
            const vec4 pl = u_ssrProbePlanes[probeI];
            if ((dot(pl.xyz, normalW) > 0.9) && (abs(dot(pl.xyz, posW) + pl.w) < probeDistTol))
               onProbePlane = true;
         }
      }
      if (onProbePlane)
      {
         gl_FragColor = u_ssrProbeParams.y > 0.5 ? vec4(0.0, 1.0, 1.0, 1.0) : vec4(0.0, 0.0, 0.0, 0.0);
         return;
      }
      if (pprPlane >= 0)
      {
         const vec2 regionSize = u_ssrHizScreen.xy; // The entry tables are full resolution
         const int eye = int(round(v_eye));
         const ivec2 pixel = ivec2(u * regionSize);
         const ivec2 regionOrigin = ivec2((pprPlane & 1) * int(regionSize.x), (pprPlane >> 1) * int(regionSize.y) + eye * 2 * int(regionSize.y));
         const vec2 packedSize = vec2(2.0 * regionSize.x, 2.0 * regionSize.y * N_EYES);
         const vec2 pprUv = (vec2(regionOrigin + pixel) + vec2(0.5, 0.5)) / packedSize;
         // Dilated payloads are negated by the fill pass: the magnitude is the fractional source
         // position, the sign marks the provenance for the debug visualization (direct scatter vs hole fill)
         const vec2 payloadRaw = texNoLod(tex_ssr_ppr, pprUv).xy;
         if (payloadRaw.x != 0.0)
         {
            gl_FragColor = u_ssrProbeParams.y > 0.5
               ? (payloadRaw.x > 0.0 ? vec4(0.0, 1.0, 0.0, 1.0) : vec4(0.45, 0.65, 0.0, 1.0))
               : vec4(0.0, 0.0, 0.0, 0.0);
            return;
         }
      }
   }
   // No backface exclusion: the decoded normal is oriented toward the viewer above, so the reflection
   // direction always points into the visible half space (dot(R, N) == dot(V, N) > 0 by construction)
   const vec3 R = reflect(-V, N);

   // March in uvz space, from the surface point to the ray end at the max distance. The origin is biased
   // along the surface normal: reflection directions close to parallel to the receiver surface race it in
   // depth (the ray z slope barely differs from the surface z slope), otherwise reporting self hits on the
   // receiver itself a few units away, masking the true reflected content (typ. ball reflections in the
   // upper playfield, seen at grazing angles)
   const float maxDist = u_ssrHizParams.x;
   const vec3 origin = posV + N * 1.5;
   // Clamp the ray end in front of the camera near plane: reflections of content behind the camera can
   // not be resolved in screen space (view space looks down -z, so the end must stay at negative z), and
   // projecting a point behind the camera flips the screen position, sending the marcher in a nonsense
   // direction. This hits curved vertical surfaces (typ. plastics arching over the playfield) whose mirror
   // direction tilts backward. The clamped ray ends at the near plane, where the fallback radiance applies.
   float rayDist = maxDist;
   if (R.z > 0.0001)
   {
      const float tBack = (-0.5 - origin.z) / R.z; // parametric distance to the near plane along the ray
      rayDist = clamp(tBack * 0.95, 0.0, maxDist);
   }
   const vec3 uvz0 = ssrViewToUvZ(origin SSR_EYE_ARG);
   const vec3 uvz1 = ssrViewToUvZ(origin + R * rayDist SSR_EYE_ARG);
   // Deterministic lockstep march: the moire this was feared to cause is instead suppressed by the
   // continuous visibility below, and temporal stability requires a stable per frame output
   vec4 hit = ssrHiZMarch(uvz0, uvz1, u_ssrHizScreen.xy, u_ssrHizParams.w, 0.0 SSR_EYE_ARG);

   // Continuous hit validation: the thickness test measures how closely the ray converged to the depth
   // surface in view space, and instead of a binary accept/reject the hit weight ramps down across the
   // tolerance window. Binary validation is what turns the hit/miss pattern into an aliased, noise like
   // image; a continuous weight makes the reflection a continuous function of the screen position.
   float quality = 0.0;
   const bool hitInside = all(greaterThanEqual(hit.xy, vec2(0.0, 0.0))) && all(lessThanEqual(hit.xy, vec2(1.0, 1.0)));
   if (hit.w > 0.0 || hitInside) // Converged, or budget exhausted inside the screen: evaluate the proximity
   {
      // Bisection refinement of the crossing position: the cell crossing march converges within the
      // final mip 0 cell, leaving up to a pixel of positional uncertainty along the ray. Where the
      // depth surface curves fast (the limb annulus of curved reflectees, typ. the balls), one pixel
      // of uv error projects to a large depth residual and genuine hits fail the thickness validation
      // below, punching holes inside the silhouettes of reflected objects. A few self correcting
      // bisection steps at full resolution tighten the crossing for every ray: each step moves along
      // the ray toward the surface side the depth comparison reports, with a halving step, so even an
      // initially misplaced position walks back to the crossing instead of diverging. The step length
      // starts at one full resolution pixel of ray travel and the direction sign follows the ray depth
      // ordering (larger z is farther from the camera in the depth buffer units the march uses).
      {
         const vec3 dirUvz = uvz1 - uvz0;
         const float xyLen = max(length(dirUvz.xy), 1e-5);
         vec3 stepv = dirUvz * ((1.0 / u_ssrHizScreen.y) / xyLen);
         vec3 pos = hit.xyz;
         UNROLL for (int refI = 0; refI < 5; refI++)
         {
            stepv *= 0.5;
            const float surfZ = texStereoNoLod(tex_depth, saturate(pos.xy)).x;
            pos += (pos.z > surfZ) ? -stepv : stepv;
         }
         hit.xy = pos.xy;
         hit.z = pos.z;
      }
      // Iteration overflow acceptance: a ray exhausting its budget while racing nearly parallel to a
      // surface ends close to it, and the content there is approximately the correct reflection (at
      // the tangent limit the reflected content is the skimmed surface itself, further along). The
      // thickness validation below is the discriminator: rays dying in open space show a large depth
      // gap and are rejected, while racing rays hugging their surface pass with a continuous weight.
      // True receiver self hits are rare in the overflow population since the ray leaves the receiver
      // pixel footprint quickly in screen space, and curved receivers legitimately mirror themselves
      // at near tangent incidence
      const float hitDepth = texStereoNoLod(tex_depth, hit.xy).x;
      const vec3 surfaceV = ssrDepthToViewPos(hit.xy, hitDepth SSR_EYE_ARG);
      const vec3 rayHitV = ssrDepthToViewPos(hit.xy, hit.z SSR_EYE_ARG);
      const float rayLen = length(rayHitV - posV);
      const float depthDelta = abs(rayHitV.z - surfaceV.z);
      // Slope aware tolerance: the depth residual of a true hit scales with the screen space slope of
      // the depth surface times the residual uv error, so a flat tolerance misreads exactly the near
      // tangent convergences of curved reflectees. The view space depth gradient of the hit neighborhood
      // measures that ill conditioning: one pixel of residual uv error allows one gradient worth of
      // extra depth gap, capped to keep thin geometry (typ. plastics) rejecting true see through misses
      const float zx1 = texStereoNoLod(tex_depth, hit.xy + vec2(w_h_height.x, 0.0)).x;
      const float zy1 = texStereoNoLod(tex_depth, hit.xy + vec2(0.0, w_h_height.y)).x;
      const float gradZview = max(abs(ssrDepthToViewPos(hit.xy + vec2(w_h_height.x, 0.0), zx1 SSR_EYE_ARG).z - surfaceV.z),
                                  abs(ssrDepthToViewPos(hit.xy + vec2(0.0, w_h_height.y), zy1 SSR_EYE_ARG).z - surfaceV.z));
      const float thickTolBase = u_ssrHizParams.y + rayLen * 0.05;
      const float thickTol = thickTolBase + min(gradZview, 3.0 * thickTolBase);
      // Wide acceptance ramp: the transition from hit to fallback must spread over several pixels to
      // read as a gradient instead of a contour line (a narrow continuous window is perceptually almost
      // as sharp as a binary test, drawing the quality isoline as a brightness crease)
      const float thickW = 1.0 - smoothstep(0.5 * thickTol, 2.0 * thickTol, depthDelta);
      // Screen edge fade: hit content near the screen edges is partial and unreliable
      const vec2 edgeDist = min(hit.xy, 1.0 - hit.xy);
      const float edgeW = saturate(min(edgeDist.x, edgeDist.y) * 20.0);
      quality = thickW * edgeW;
      // No distance fade: the reflected content of a pinball table is mostly its own distant interior
      // (upper playfield structures, backbox, cabinet walls), several hundreds of units away. Cutting
      // it off discards valid hits exactly where the open playfield reflections live, and since the
      // cutoff distance is view dependent it shows as a brightness discontinuity line across the
      // playfield, moving with the camera orientation. Long rays are naturally limited by the march
      // iteration budget and their growing thickness tolerance instead.
   }

   // Sample the prefiltered color pyramid at the mip matching the lobe footprint: the cone starts with a null
   // section at the receiver and opens with the lobe aperture, so its section at the hit distance, projected back
   // to the screen, is independent of the distance (screen space cone tracing): aperture x projection scale, the
   // reflection direction deviation of the GGX lobe being proportional to the squared perceptual roughness
   const float projScale = 0.5 * u_ssrHizScreen.y * mProj[1][1]; // vertical pixels per projected unit at unit distance
   const float footprintPixels = max(aperture * projScale, 1.0); // the aperture is the characteristic reflection deviation of the widened lobe, in radians
   const float colorLod = clamp(log2(footprintPixels), 0.0, u_ssrHizParams.w);

   const vec2 sampleUV = saturate(hit.xy);
   const vec3 hitRad = texStereoLod(tex_ssr_color, sampleUV, colorLod).rgb;
   // Final fallback of the reflection chain: the environment lighting, sampled in the reflection
   // direction at the roughness filtered mip. This is the same content the base shading integrates for
   // its indirect specular, continuous everywhere by construction: a continuous approximate baseline is
   // perceptually preferable to the alternation of hits and black misses, binary covered/uncovered
   // coverage at pixel frequency being the curved surface moire
   const vec3 wR = mul(mPprViewInv, vec4(R, 0.0)).xyz; // Rotation only (rigid transform)
   const float envLod = clampedRoughness * log2(fenvEmissionScale_TexWidth.y);
   const vec3 fallbackRad = texture2DLod(tex_pbr_env, ray_to_equirectangular_uv(normalize(wR)), envLod).rgb * fenvEmissionScale_TexWidth.x;
   const vec3 radiance = mix(fallbackRad, hitRad, quality);

   if (u_ssrProbeParams.y > 0.5)
   {
      // Debug visualization of the reflection sources, the channels mixing with the same weights as
      // the radiance composition: cyan = probe exact planar reflection, green = pixel-projected exact
      // planar reflection (olive when dilation filled rather than direct scatter), blue = marched
      // screen space hit, yellow = the march converged but the hit was rejected (thickness or screen
      // edge), magenta = environment fallback of a reflection direction tilting backward behind the
      // camera (content unresolvable in screen space), orange = the march left the screen, red = the
      // march exhausted its iteration budget without converging (parallel racing), white = no
      // reflection strength authored. Black means sky or no depth
      const float marchW = quality;
      const float fallbackW = 1.0 - quality;
      vec3 fallbackColor;
      if (R.z > 0.0001)
         fallbackColor = vec3(1.0, 0.0, 1.0); // Environment fallback: the reflection direction tilts backward behind the camera, unresolvable in screen space
      else if (hit.w > 0.0)
         fallbackColor = vec3(1.0, 0.8, 0.0); // Converged but rejected
      else if (any(lessThan(hit.xy, vec2(0.0, 0.0))) || any(greaterThan(hit.xy, vec2(1.0, 1.0))))
         fallbackColor = vec3(1.0, 0.45, 0.0); // March left the screen
      else
         fallbackColor = vec3(1.0, 0.1, 0.0); // Iteration overflow (parallel racing)
      gl_FragColor = vec4(marchW * vec3(0.0, 0.2, 1.0) + fallbackW * fallbackColor, 1.0);
      return;
   }

   gl_FragColor = vec4(radiance, 1.0);
}
