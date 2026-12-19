// license:GPLv3+

// Temporal accumulation of the deterministic HiZ SSR march: reprojects the previous frame accumulation
// along the receiver surface motion vectors (written to the depth prepass color attachment), clamps
// it to the current frame 3x3 neighborhood (variance clipping) and blends with a per pixel adaptive
// weight derived from the accumulation age. The per frame input is noise free by construction
// (deterministic cone tracing), so this is a mild stabilizer for the residual marching and half
// resolution aliasing rather than a Monte Carlo convergence engine, and the anti sticking measures
// (motion/visibility adaptive blend weight, disocclusion detection against the history surface
// identity) keep it responsive to reflected content changes. Runs at half resolution.
// Outputs: attachment 0 = accumulated reflection (rgb = radiance, a unused)
//          attachment 1 = accumulation data (x = age, y = depth, zw = normal xy)

#ifdef STEREO
$input v_texcoord0, v_eye
#else
$input v_texcoord0
#endif

#include "common.sh"

uniform vec4 w_h_height; // xy = inverse half resolution size
uniform vec4 u_ssrTemporal; // x = minimum blend weight (alpha floor), y = motion rejection scale, zw unused

SAMPLER2DSTEREO(tex_fb_filtered,       0);  // Current frame spatially filtered march
SAMPLER2DSTEREO(tex_depth,             4);  // Depth prepass depth attachment
SAMPLER2DSTEREO(tex_normals,           6);  // Depth prepass color attachment: xy = shaded normal, zw = motion vector
SAMPLER2DSTEREO(tex_ssr_history,       14); // Previous frame accumulation
SAMPLER2DSTEREO(tex_ssr_history_data,  15); // Previous frame accumulation data (x = age, y = depth, zw = normal xy)

void main()
{
   const vec2 u = v_texcoord0;

   const vec4 current = texStereoNoLod(tex_fb_filtered, u);

   // Reproject along the receiver surface motion vector (uv displacement from the previous to the current frame)
   const vec2 motion = texStereoNoLod(tex_normals, u).zw;
   const vec2 prevUV = u - motion;
   const bool inside = all(greaterThanEqual(prevUV, vec2(0.0, 0.0))) && all(lessThanEqual(prevUV, vec2(1.0, 1.0)));

   vec4 history = inside ? texStereoNoLod(tex_ssr_history, prevUV) : vec4_splat(0.0);
   const vec4 historyData = inside ? texStereoNoLod(tex_ssr_history_data, prevUV) : vec4_splat(0.0);
   float age = historyData.x;

   // Disocclusion detection: the reprojection only tracks the receiver surface motion, so a pixel whose
   // occluder changed (typ. the ball rolling over the playfield) reprojects onto history written for a
   // different surface. The history data carries the depth and normal of the surface it was accumulated
   // for: reject it when it does not match the current surface (the comparison is loose since depth is
   // nonlinear and the camera may be moving, false rejections only cost a frame of reaccumulation)
   const float depth0 = texStereoNoLod(tex_depth, u).x;
   const vec2 n0 = texStereoNoLod(tex_normals, u).xy;
   const float depthDiff = abs(depth0 - historyData.y) / max(max(depth0, historyData.y), 0.0001);
   const bool disoccluded = inside && age > 0.0 && (depthDiff > 0.02 || min(length(n0 - historyData.zw), length(n0 + historyData.zw)) > 0.3); // sign agnostic normal compare: the encoding is z-positive-flipped
   if (disoccluded)
   {
      history = vec4_splat(0.0);
      age = 0.0;
   }

   // 3x3 neighborhood clamp of the history against the current frame (variance clipping on the radiance)
   vec3 mean = vec3(0.0, 0.0, 0.0);
   vec3 mean2 = vec3(0.0, 0.0, 0.0);
   UNROLL for (int dy = -1; dy <= 1; dy++)
      UNROLL for (int dx = -1; dx <= 1; dx++)
      {
         const vec3 c = texStereoNoLod(tex_fb_filtered, u + vec2(float(dx), float(dy)) * w_h_height.xy).rgb;
         mean += c;
         mean2 += c * c;
      }
   mean /= 9.0;
   mean2 /= 9.0;
   const vec3 variance = sqrt(max(mean2 - mean * mean, vec3(0.0, 0.0, 0.0)));
   const vec3 dev = variance * 1.5 + mean * 0.1 + 0.005;
   const vec3 unclamped = history.rgb;
   history.rgb = clamp(history.rgb, mean - dev, mean + dev);
   history.a = clamp(history.a, 0.0, 1.0);
   // Firefly rejection: rare bright hits otherwise enter the accumulation unchecked and persist as speckle
   const vec3 currentClamped = min(current.rgb, mean + dev * 2.0);

   // Adaptive blend: 1/(age+1) accumulation converging to the minimum weight, raised under motion (the clamp
   // already handles small disocclusions, but fast displacements need quicker adaptation)
   age = min(age, 256.0);
   float alpha = max(1.0 / (age + 1.0), u_ssrTemporal.x);
   const float motionMag = length(motion) / max(w_h_height.x, w_h_height.y); // in half res texels
   alpha = max(alpha, saturate(motionMag * u_ssrTemporal.y));
   // Clamp violation rejection: reflected content does not follow the receiver surface motion vectors
   // (a moving ball reflected in a static rail reprojects to itself while its reflection moves), so the
   // reprojection is wrong exactly where the reflected content changes. The neighborhood clamp detects
   // the mismatch: scale the blend weight with the violation magnitude (in units of the clamp box width),
   // trading accumulation for responsiveness where the history is provably stale.
   const float violation = length(unclamped - history.rgb) / (length(dev) + 0.005);
   // Deadzone: noise level violations (fractions of the box width) are the normal state of noisy input,
   // counting them would keep alpha high forever and prevent convergence (permanent temporal boil)
   alpha = max(alpha, saturate(violation * 0.5 - 0.5));
   if (!inside)
      alpha = 1.0;

   vec4 result = mix(history, vec4(currentClamped, current.a), alpha);
   // The accumulation age grows while the reprojection is valid, reset on disocclusion (it must not
   // be tied to the alpha: age 0 gives alpha 1, which would otherwise freeze the accumulation at birth)
   const float newAge = inside && !disoccluded ? age + 1.0 : 0.0;

   gl_FragData[0] = result;
   gl_FragData[1] = vec4(newAge, depth0, n0.x, n0.y);
}
