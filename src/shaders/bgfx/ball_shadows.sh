// license:GPLv3+

// Shared shader file used by bulb lights and basic shaders for computing raytraced shadows

#define NUM_BALLS 16 // also adapt renderview and shader when changing

uniform vec4 balls[NUM_BALLS];
uniform vec4 lightRadius; // single float, passed as vec4 (BGFX does not support float uniforms)

// Exact cosine-weighted solid angle of a spherical cap clipped by the surface horizon, used for
// analytic occlusion of the environment by balls. Derivation: the cosine-weighted solid angle is the area
// of the cap's orthographic projection onto the Nusselt disk. The cap boundary projects to an ellipse
// whose intersections with the disk rim always lie on a single straight line, so the clipped area
// decomposes into elementary circular/elliptical segments. Ball centers below the horizon are exact too,
// through the mirror recursion I(phi) = pi sin(theta)^2 cos(phi) + I(pi - phi).
// Validated against Monte Carlo integration over the full parameter range.

// Area of the unit disk half-clip x >= xi (circular segment), clamped for xi outside [-1, 1].
float cap_segment_area(const float xi)
{
	const float x = clamp(xi, -1.0, 1.0);
	return acos(x) - x * sqrt(saturate(1.0 - x * x));
}

// Cosine-weighted cap occlusion for phi in [0, pi/2] (cap center at or above the horizon).
float cap_cosine_occlusion_above(const float theta, const float phi)
{
	const float st = sin(theta), ct = cos(theta);
	const float sp = sin(phi), cp = cos(phi);
	if (phi + theta <= PI * 0.5) // cap fully above the horizon: projected ellipse fully inside the disk
		return PI * st * st * cp;
	const float x0 = ct / max(sp, 1e-6); // horizon line in the projection plane
	const float ex = ct * sp;            // ellipse center
	const float a = st * cp;             // ellipse semi axis along x
	const float b = st;                  // ellipse semi axis along y
	float occ = cap_segment_area(x0);    // disk region where the cap reaches the horizon plane
	if (a > 1e-6)                        // degenerate (edge-on) ellipse carries no area
		occ += a * b * (PI - cap_segment_area((x0 - ex) / a)); // ellipse part left of the horizon line
	return occ;
}

// Cosine-weighted solid angle of the spherical cap of half angle theta whose center sits at angle phi
// from the shading normal, integrated over the upper hemisphere only (exact horizon clipping).
float cap_cosine_occlusion(const float theta, const float phi)
{
	if (phi <= PI * 0.5)
		return cap_cosine_occlusion_above(theta, phi);
	const float st = sin(theta);
	// Below-horizon center: full-cap signed integral plus the mirrored above-horizon occlusion.
	return PI * st * st * cos(phi) + cap_cosine_occlusion_above(theta, PI - phi);
}

// Analytic occlusion of the environment by the balls: x = diffuse visibility (exact horizon-clipped
// cosine-weighted cap occlusion), y = specular visibility (smoothstep cone-cone test against the
// reflection direction, widened by the roughness lobe angle).
// wN must be the geometric shading-frame normal in playfield space, wR the world reflection direction.
//
// The raw cap occlusion is exact only for a perfectly absorbing ball in a uniform environment, and the
// balls are the opposite of that: chrome mirrors. A perfect mirror ball inside a uniform environment is
// indistinguishable from the environment itself in every direction (it reflects radiance L back wherever
// it intercepts radiance L), so when the re-scattered energy escapes freely the correct net occlusion
// tends to zero, not the cap value. But the energy does not escape freely close to the ball: the light
// the ball reflects toward a nearby surface is largely recaptured into mutual ball-surface ping-pong,
// where every bounce on the surface absorbs its diffuse fraction, and almost nothing comes back out of
// the crevice near the contact point. The effective absorption is therefore distance dependent: full
// black-hole occlusion at contact, vanishing in the far field. The squared sine of the angular radius,
// (r/d)^2, is the proxy: it is the solid-angle measure of the mutual visibility driving the recapture,
// it reaches 1 exactly at contact, and it falls off fast enough that walls a couple of diameters away
// only keep the faint residual of the non-uniform environment (the intercepted directions look back
// toward the playfield and the lower walls, usually the dimmer parts).
vec2 get_ball_env_occlusion(const vec3 wPos, const vec3 wN, const vec3 wR, const float lobeAngle)
{
	float diffuseVis = 1.0;
	float specularVis = 1.0;
	for (int i = 0; i < NUM_BALLS; i++)
	{
		const float ball_r = balls[i].w;
		BRANCH if (ball_r == 0.0) // list is padded with radius 0 entries
			break;
		const vec3 toBall = balls[i].xyz - wPos;
		const float d2 = dot(toBall, toBall);
		const float r2 = ball_r * ball_r;
		BRANCH if (d2 < r2 * 10000.0) // angular radius above ~0.01 rad, else occlusion is negligible
		{
			const float absorb = saturate(r2 / d2); // interreflection recapture: 1 at contact, fading with squared distance
			const float d = sqrt(d2);
			const float theta = asin(saturate(ball_r / d));
			const float phi = acos(clamp(dot(wN, toBall) / d, -1.0, 1.0));
			diffuseVis *= 1.0 - absorb * saturate(cap_cosine_occlusion(theta, phi) * (1.0 / PI));
			const float ang = acos(clamp(dot(wR, toBall) / d, -1.0, 1.0));
			specularVis *= mix(1.0, smoothstep(theta, theta + max(lobeAngle, 1e-3), ang), absorb);
		}
	}
	return vec2(diffuseVis, specularVis);
}

// Raytraced ball shadows, culled per light: only the balls whose bit is set in the mask are tested
// (bit i = ball i, integer-valued float). The mask early-outs at the highest set bit. light_r is the
// emitter radius driving the penumbra width.
float get_light_ball_shadow_masked(const vec3 light_pos, const vec3 light_dir, const float light_dist, const float light_r, float mask)
{
	float result = 1.0;
	for (int i = 0; i < NUM_BALLS; i++)
	{
		BRANCH if (mask < 0.5) // highest set bit consumed: nothing left to test
			return result;
		const float inMask = mod(mask, 2.0);
		mask = floor(mask * 0.5);
		const float ball_r = balls[i].w;
		BRANCH if (inMask > 0.5 && ball_r > 0.0)
		{
			const vec3 ball_pos = balls[i].xyz;
			const vec3 light_ball_ray = ball_pos - light_pos;
			const float dot_lbr_lr_divld = dot(light_ball_ray, light_dir) / (light_dist * light_dist);
			// Don't cast shadow behind the light or before occluder
			BRANCH if (dot_lbr_lr_divld > 0.0 && dot_lbr_lr_divld < 1.0)
			{
				const vec3 dist = light_ball_ray - dot_lbr_lr_divld * light_dir;
				const float d2 = length(dist);
				const float smoothness = light_r - light_r * dot_lbr_lr_divld;
				const float light_inside_ball_sqr = saturate((light_ball_ray.x*light_ball_ray.x + light_ball_ray.y*light_ball_ray.y)/(ball_r*ball_r)); // fade to 1 if light inside ball
				result *= 1.0 + light_inside_ball_sqr*(-1.0 + 0.1 + 0.9 * smoothstep(ball_r-smoothness, ball_r+smoothness, d2));
			}
		}
	}
	return result;
}

// Raytraced ball shadows
float get_light_ball_shadow(const vec3 light_pos, const vec3 light_dir, const float light_dist)
{
	float result = 1.0;
	for (int i = 0; i < NUM_BALLS; i++)
	{
		const float ball_r = balls[i].w;
		BRANCH if (ball_r == 0.0) // early out as soon as first 'invalid' ball is detected
			return result;
		const vec3 ball_pos = balls[i].xyz;
		const vec3 light_ball_ray = ball_pos - light_pos;
		const float dot_lbr_lr_divld = dot(light_ball_ray, light_dir) / (light_dist * light_dist);
		// Don't cast shadow behind the light or before occluder
		BRANCH if (dot_lbr_lr_divld > 0.0 && dot_lbr_lr_divld < 1.0)
		{
			const vec3 dist = light_ball_ray - dot_lbr_lr_divld * light_dir;
			const float d2 = length(dist);
			const float light_r = lightRadius.x;
			const float smoothness = light_r - light_r * dot_lbr_lr_divld;
			const float light_inside_ball_sqr = saturate((light_ball_ray.x*light_ball_ray.x + light_ball_ray.y*light_ball_ray.y)/(ball_r*ball_r)); // fade to 1 if light inside ball
			result *= 1.0 + light_inside_ball_sqr*(-1.0 + 0.1 + 0.9 * smoothstep(ball_r-smoothness, ball_r+smoothness, d2));
		}
	}
	return result;
}
