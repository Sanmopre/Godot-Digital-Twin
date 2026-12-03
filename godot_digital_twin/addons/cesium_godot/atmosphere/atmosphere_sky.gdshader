// Physically based sky (Hillaire 2020): samples the LUTs computed by atmosphere.gd.
// Engine space must be the local East-Up-South frame (CesiumGeoreference frame_type =
// Local Horizontal) with the camera at the origin: "up" at the camera is +Y.
shader_type sky;

uniform sampler2D transmittance_lut : filter_linear, repeat_disable;
uniform sampler2D sky_view_lut : filter_linear, repeat_disable;
uniform sampler2D sky_view_moon_lut : filter_linear, repeat_disable;
uniform sampler2D star_map : filter_linear, repeat_enable;
uniform sampler2D multiscattering_lut : filter_linear, repeat_disable;

uniform float bottom_radius = 6360.0; // km
uniform float top_radius = 6460.0;    // km
uniform float camera_radius = 6361.0; // km

uniform vec3 sun_direction = vec3(0.0, 1.0, 0.0);
uniform vec3 sun_color = vec3(1.0);
// Multiplies all luminances (which are relative to the solar illuminance):
// pi * solar illuminance (lux) * exposure (display units per lux)
uniform float luminance_scale = 3.14159;
uniform float sun_angular_radius = 0.004654; // radians
// The sun disk is far brighter than any display; this scales it before tonemapping.
uniform float sun_disk_scale = 0.02;

uniform vec3 moon_direction = vec3(0.0, -1.0, 0.0);
uniform float moon_angular_radius = 0.004520; // radians
uniform float moon_albedo = 0.12;
// Visual aid (1 = physical).
uniform float moon_scale = 1.0;
// Moonlight outside the atmosphere relative to sunlight (phase included): lights the night sky.
uniform float moon_illuminance_ratio = 0.0;
// Airglow and unresolved stars, relative to the solar illuminance (dimmed near the horizon by extinction).
uniform float airglow = 0.0;

uniform mat3 engine_to_stars = mat3(1.0); // engine direction -> J2000 equatorial
uniform float star_intensity = 1.0;

// Medium (for the per-pixel ray march used near and above the top of the atmosphere,
// where the sky-view LUT is not valid). Same units as AtmosphereParameters: 1/km, km.
uniform vec3 rayleigh_scattering = vec3(5.802e-3, 13.558e-3, 33.1e-3);
uniform float rayleigh_exp = -0.125;   // -1 / scale height
uniform float mie_scattering = 3.996e-3;
uniform float mie_absorption = 4.4e-3;
uniform float mie_g = 0.8;
uniform float mie_exp = -0.8333;
uniform vec3 ozone_absorption = vec3(0.65e-3, 1.881e-3, 0.085e-3);
uniform float ozone_center = 25.0;
uniform float ozone_half_width = 15.0;
uniform vec3 ground_albedo = vec3(0.3);
// Blend from the LUT to the ray march between these heights below the top (km)
uniform float space_blend_start = 10.0;
uniform float space_blend_end = 2.0;
uniform int space_steps = 32;


float from_unit_to_sub_uvs(float u, float res) { return (u + 0.5 / res) * (res / (res + 1.0)); }

// Nearest non-negative intersection with a sphere centred at the origin, or -1.
float ray_sphere(vec3 o, vec3 d, float radius) {
	float b = dot(o, d);
	float c = dot(o, o) - radius * radius;
	float disc = b * b - c;
	if (disc < 0.0) {
		return -1.0;
	}
	float s = sqrt(disc);
	if (-b - s >= 0.0) {
		return -b - s;
	}
	if (-b + s >= 0.0) {
		return -b + s;
	}
	return -1.0;
}

vec2 transmittance_uv(float r, float mu) {
	float H = sqrt(max(top_radius * top_radius - bottom_radius * bottom_radius, 0.0));
	float rho = sqrt(max(r * r - bottom_radius * bottom_radius, 0.0));
	float disc = r * r * (mu * mu - 1.0) + top_radius * top_radius;
	float d = max(0.0, -r * mu + sqrt(max(disc, 0.0)));
	float d_min = top_radius - r;
	float d_max = rho + H;
	return vec2((d - d_min) / (d_max - d_min), rho / H);
}

bool hits_ground(float r, float mu) {
	return mu < 0.0 && r * r * (mu * mu - 1.0) + bottom_radius * bottom_radius >= 0.0;
}

float horizontal_cos(vec3 d, vec3 light) {
	vec2 dh = d.xz;
	vec2 lh = light.xz;
	return (dot(dh, dh) > 1e-10 && dot(lh, lh) > 1e-10) ? dot(normalize(dh), normalize(lh)) : 1.0;
}

vec2 sky_view_uv(float r, float view_zenith_cos, float light_view_cos, bool ground) {
	float v_horizon = sqrt(max(r * r - bottom_radius * bottom_radius, 0.0));
	float beta = acos(clamp(v_horizon / r, -1.0, 1.0));
	float zenith_horizon_angle = PI - beta;
	float v;
	if (!ground) {
		float c = acos(clamp(view_zenith_cos, -1.0, 1.0)) / zenith_horizon_angle;
		c = 1.0 - sqrt(max(1.0 - c, 0.0));
		v = c * 0.5;
	} else {
		float c = (acos(clamp(view_zenith_cos, -1.0, 1.0)) - zenith_horizon_angle) / beta;
		v = sqrt(max(c, 0.0)) * 0.5 + 0.5;
	}
	float u = sqrt(clamp(-light_view_cos * 0.5 + 0.5, 0.0, 1.0));
	vec2 size = vec2(textureSize(sky_view_lut, 0));
	return vec2(from_unit_to_sub_uvs(u, size.x), from_unit_to_sub_uvs(v, size.y));
}

// Transmittance from radius r along mu to space; valid above the top of the atmosphere too
// (moves the origin to the atmosphere entry point). Rays that hit the planet return 0.
vec3 view_transmittance(float r, float mu) {
	if (r > top_radius) {
		float disc = r * r * (mu * mu - 1.0) + top_radius * top_radius;
		if (disc < 0.0 || mu > 0.0) {
			return vec3(1.0); // misses the atmosphere
		}
		float t = -r * mu - sqrt(disc);
		mu = (r * mu + t) / top_radius;
		r = top_radius;
	}
	return textureLod(transmittance_lut, transmittance_uv(r, mu), 0.0).rgb;
}

vec3 multiscattering(float r, float mu_s) {
	vec2 uv = vec2(clamp(mu_s * 0.5 + 0.5, 0.0, 1.0), clamp((r - bottom_radius) / (top_radius - bottom_radius), 0.0, 1.0));
	vec2 size = vec2(textureSize(multiscattering_lut, 0));
	return textureLod(multiscattering_lut, vec2(from_unit_to_sub_uvs(uv.x, size.x), from_unit_to_sub_uvs(uv.y, size.y)), 0.0).rgb;
}

float rayleigh_phase(float c) {
	return 3.0 / (16.0 * PI) * (1.0 + c * c);
}

float cornette_shanks_phase(float g, float c) {
	float k = 3.0 / (8.0 * PI) * (1.0 - g * g) / (2.0 + g * g);
	return k * (1.0 + c * c) / pow(max(1.0 + g * g - 2.0 * g * c, 1e-4), 1.5);
}

// In-scattering of one light along a ray (relative to that light's illuminance), with the
// lit planet surface when the ray hits it. o in km, planet centre at the origin.
vec3 march_light(vec3 o, vec3 d, vec3 light, out vec3 throughput) {
	throughput = vec3(1.0);
	float t_top = ray_sphere(o, d, top_radius);
	float t_start = 0.0;
	if (dot(o, o) > top_radius * top_radius) {
		if (t_top < 0.0) {
			return vec3(0.0);
		}
		t_start = t_top; // enter the atmosphere
		float b = dot(o, d);
		float c = dot(o, o) - top_radius * top_radius;
		t_top = -b + sqrt(max(b * b - c, 0.0)); // exit
	}
	float t_bottom = ray_sphere(o, d, bottom_radius);
	float t_end = t_bottom >= 0.0 ? t_bottom : t_top;
	if (t_end <= t_start) {
		return vec3(0.0);
	}
	float dt = (t_end - t_start) / float(space_steps);
	float cos_theta = dot(light, d);
	float pr_ = rayleigh_phase(cos_theta);
	float pm_ = cornette_shanks_phase(mie_g, cos_theta);
	vec3 L = vec3(0.0);
	for (int i = 0; i < space_steps; i++) {
		vec3 P = o + (t_start + (float(i) + 0.5) * dt) * d;
		float pr = length(P);
		float h = max(pr - bottom_radius, 0.0);
		float dr = exp(rayleigh_exp * h);
		float dm = exp(mie_exp * h);
		float doz = max(0.0, 1.0 - abs(h - ozone_center) / ozone_half_width);
		vec3 rs = rayleigh_scattering * dr;
		float ms = mie_scattering * dm;
		vec3 scat = rs + vec3(ms);
		vec3 ext = max(scat + vec3(mie_absorption * dm) + ozone_absorption * doz, vec3(1e-9));
		float mu_s = dot(light, P / pr);
		float shadow = ray_sphere(P, light, bottom_radius) >= 0.0 ? 0.0 : 1.0;
		vec3 S = shadow * textureLod(transmittance_lut, transmittance_uv(pr, mu_s), 0.0).rgb * (rs * pr_ + vec3(ms * pm_))
				+ multiscattering(pr, mu_s) * scat;
		vec3 st = exp(-ext * dt);
		L += throughput * (S - S * st) / ext;
		throughput *= st;
	}
	if (t_bottom >= 0.0) {
		vec3 n = normalize(o + t_bottom * d);
		float mu_s = dot(light, n);
		L += throughput * textureLod(transmittance_lut, transmittance_uv(bottom_radius, mu_s), 0.0).rgb
				* max(mu_s, 0.0) * ground_albedo / PI;
	}
	return L;
}

vec3 moon_luminance(vec3 d) {
	float c = dot(d, moon_direction);
	float cos_r = cos(moon_angular_radius * 1.02);
	if (c < cos_r) {
		return vec3(0.0);
	}
	// Sphere impostor: position on the visible disk, normal facing the viewer
	vec3 m = moon_direction;
	vec3 t1 = normalize(abs(m.y) < 0.99 ? cross(m, vec3(0.0, 1.0, 0.0)) : cross(m, vec3(1.0, 0.0, 0.0)));
	vec3 t2 = cross(m, t1);
	vec2 q = vec2(dot(d, t1), dot(d, t2)) / tan(moon_angular_radius);
	float q2 = dot(q, q);
	float edge = 1.0 - smoothstep(0.96, 1.0, q2);
	if (edge <= 0.0) {
		return vec3(0.0);
	}
	vec3 n = normalize(-m * sqrt(max(1.0 - q2, 0.0)) + t1 * q.x + t2 * q.y);
	float lit = max(dot(n, sun_direction), 0.0);
	// A few low-frequency "maria" so the disk does not look like a flat ball
	float maria = 0.75 + 0.25 * smoothstep(-0.3, 0.6, sin(q.x * 3.1 + 1.3) * sin(q.y * 2.7 - 0.4) + 0.4 * sin(q.x * 7.0 + q.y * 5.0));
	return vec3(1.0, 0.98, 0.95) * moon_albedo * maria / PI * lit * edge;
}

void sky() {
	vec3 d = normalize(EYEDIR);
	float r = max(camera_radius, bottom_radius + 0.001);
	float mu = d.y;
	bool ground = hits_ground(r, mu);

	// Near and above the top of the atmosphere the sky-view LUT is not valid: ray march instead
	float space = smoothstep(top_radius - space_blend_start, top_radius - space_blend_end, r);
	vec3 L = vec3(0.0);
	if (space < 1.0) {
		float rl = min(r, top_radius - 0.01);
		L = textureLod(sky_view_lut, sky_view_uv(rl, mu, horizontal_cos(d, sun_direction), ground), 0.0).rgb;
		if (moon_illuminance_ratio > 0.0) {
			// Moonlit sky: the same atmosphere lit from the moon's direction
			L += textureLod(sky_view_moon_lut, sky_view_uv(rl, mu, horizontal_cos(d, moon_direction), ground), 0.0).rgb
					* moon_illuminance_ratio * vec3(0.95, 0.97, 1.0);
		}
	}
	if (space > 0.0) {
		vec3 o = vec3(0.0, r, 0.0);
		vec3 tp;
		vec3 Lm = march_light(o, d, sun_direction, tp);
		if (moon_illuminance_ratio > 0.0) {
			Lm += march_light(o, d, moon_direction, tp) * moon_illuminance_ratio * vec3(0.95, 0.97, 1.0);
		}
		L = mix(L, Lm, space);
	}
	vec3 color = L * sun_color;
	vec3 t_view = view_transmittance(r, mu);
	if (!ground) {
		color += airglow * vec3(0.55, 0.68, 1.0) * mix(vec3(1.0), t_view, 0.6);
	}

	if (!AT_CUBEMAP_PASS && !ground) {
		vec3 t = t_view;
		// Sun disk with an approximate per-channel limb darkening (bluer light darkens more at the limb)
		float cos_sun = dot(d, sun_direction);
		float cos_disk = cos(sun_angular_radius);
		if (cos_sun > cos_disk) {
			float x = clamp(sqrt(max(1.0 - cos_sun * cos_sun, 0.0)) / sin(sun_angular_radius), 0.0, 1.0);
			float mu_limb = sqrt(max(1.0 - x * x, 0.0));
			vec3 limb = pow(vec3(mu_limb), vec3(0.482, 0.522, 0.643)); // R, G, B exponents
			float disk_radiance = 1.0 / (PI * sun_angular_radius * sun_angular_radius);
			color += t * sun_color * limb * disk_radiance * sun_disk_scale;
		}
		color += t * sun_color * moon_luminance(d) * moon_scale;
		// Stars, in J2000 equatorial coordinates (equirectangular map)
		vec3 s = engine_to_stars * d;
		vec2 star_uv = vec2(fract(atan(s.y, s.x) / (2.0 * PI)), acos(clamp(s.z, -1.0, 1.0)) / PI);
		vec4 star = textureLod(star_map, star_uv, 0.0);
		// Brightness is stored as rgb * a^4 (8-bit friendly)
		color += t * star.rgb * pow(star.a, 4.0) * star_intensity;
	}
	COLOR = color * luminance_scale;
}
