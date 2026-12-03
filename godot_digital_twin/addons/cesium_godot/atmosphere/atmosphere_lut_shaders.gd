extends RefCounted
## GLSL compute shaders for the atmosphere lookup tables (Hillaire 2020, "A Scalable and
## Production Ready Sky and Atmosphere Rendering Technique"). Compiled at runtime with
## RenderingDevice, so no .glsl import or #include support is needed.
##
## Conventions (all LUT shaders): kilometres, planet centre at the origin, Z up.
## Binding 0 = parameters, binding 1 = output image, 2 = transmittance LUT, 3 = multiple scattering LUT.

const TRANSMITTANCE_SIZE := Vector2i(256, 64)
const MULTISCATTERING_SIZE := Vector2i(32, 32)
const SKY_VIEW_SIZE := Vector2i(192, 108)

const COMMON := """
#version 450
#define PI 3.14159265358979

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(set = 0, binding = 0, std430) restrict readonly buffer Params {
	vec4 radii;      // x bottom radius, y top radius, z camera radius (km)
	vec4 rayleigh;   // xyz scattering (1/km), w = -1 / scale height
	vec4 mie;        // x scattering, y absorption, z anisotropy g, w = -1 / scale height
	vec4 ozone;      // xyz absorption (1/km), w layer centre (km)
	vec4 misc;       // x ozone half width (km), y sun zenith cosine (sky view)
	vec4 albedo;     // xyz ground albedo
	vec4 sun_color;  // xyz
} p;

struct Medium {
	vec3 scattering;
	vec3 extinction;
	vec3 rayleigh_scattering;
	float mie_scattering;
};

Medium sample_medium(float r) {
	float h = max(r - p.radii.x, 0.0);
	float dr = exp(p.rayleigh.w * h);
	float dm = exp(p.mie.w * h);
	float doz = max(0.0, 1.0 - abs(h - p.ozone.w) / p.misc.x);
	Medium m;
	m.rayleigh_scattering = p.rayleigh.xyz * dr;
	m.mie_scattering = p.mie.x * dm;
	m.scattering = m.rayleigh_scattering + vec3(m.mie_scattering);
	m.extinction = m.scattering + vec3(p.mie.y * dm) + p.ozone.xyz * doz;
	return m;
}

// Nearest non-negative intersection distance with a sphere centred at the origin, or -1.
float ray_sphere(vec3 o, vec3 d, float radius) {
	float b = dot(o, d);
	float c = dot(o, o) - radius * radius;
	float disc = b * b - c;
	if (disc < 0.0) {
		return -1.0;
	}
	float s = sqrt(disc);
	float t0 = -b - s;
	float t1 = -b + s;
	if (t0 >= 0.0) {
		return t0;
	}
	if (t1 >= 0.0) {
		return t1;
	}
	return -1.0;
}

float rayleigh_phase(float c) {
	return 3.0 / (16.0 * PI) * (1.0 + c * c);
}

float cornette_shanks_phase(float g, float c) {
	float k = 3.0 / (8.0 * PI) * (1.0 - g * g) / (2.0 + g * g);
	return k * (1.0 + c * c) / pow(max(1.0 + g * g - 2.0 * g * c, 1e-4), 1.5);
}

float from_unit_to_sub_uvs(float u, float res) { return (u + 0.5 / res) * (res / (res + 1.0)); }
float from_sub_uvs_to_unit(float u, float res) { return (u - 0.5 / res) * (res / (res - 1.0)); }

// Bruneton's transmittance parameterisation (rays that do not hit the ground).
vec2 transmittance_uv(float r, float mu) {
	float bottom = p.radii.x;
	float top = p.radii.y;
	float H = sqrt(max(top * top - bottom * bottom, 0.0));
	float rho = sqrt(max(r * r - bottom * bottom, 0.0));
	float disc = r * r * (mu * mu - 1.0) + top * top;
	float d = max(0.0, -r * mu + sqrt(max(disc, 0.0)));
	float d_min = top - r;
	float d_max = rho + H;
	return vec2((d - d_min) / (d_max - d_min), rho / H);
}

void uv_to_transmittance(vec2 uv, out float r, out float mu) {
	float bottom = p.radii.x;
	float top = p.radii.y;
	float H = sqrt(max(top * top - bottom * bottom, 0.0));
	float rho = H * uv.y;
	r = sqrt(rho * rho + bottom * bottom);
	float d_min = top - r;
	float d_max = rho + H;
	float d = d_min + uv.x * (d_max - d_min);
	mu = d == 0.0 ? 1.0 : (H * H - rho * rho - d * d) / (2.0 * r * d);
	mu = clamp(mu, -1.0, 1.0);
}
"""

const LUT_SAMPLERS := """
layout(set = 0, binding = 2) uniform sampler2D transmittance_lut;

vec3 transmittance_to_top(float r, float mu) {
	return textureLod(transmittance_lut, transmittance_uv(r, mu), 0.0).rgb;
}

#ifdef USE_MULTISCATTERING
layout(set = 0, binding = 3) uniform sampler2D multiscattering_lut;

vec3 multiscattering(float r, float mu_s) {
	vec2 uv = vec2(clamp(mu_s * 0.5 + 0.5, 0.0, 1.0),
			clamp((r - p.radii.x) / (p.radii.y - p.radii.x), 0.0, 1.0));
	uv = vec2(from_unit_to_sub_uvs(uv.x, 32.0), from_unit_to_sub_uvs(uv.y, 32.0));
	return textureLod(multiscattering_lut, uv, 0.0).rgb;
}
#endif

// Single scattering (+ multiple scattering from the LUT when available) along a ray.
// Returns luminance for a sun illuminance of 1; f_ms is the multiple-scattering transfer.
vec3 integrate(vec3 o, vec3 d, vec3 sun, int steps, bool add_ground, bool uniform_phase, out vec3 f_ms) {
	f_ms = vec3(0.0);
	float t_bottom = ray_sphere(o, d, p.radii.x);
	float t_top = ray_sphere(o, d, p.radii.y);
	if (t_top < 0.0) {
		return vec3(0.0);
	}
	float t_max = t_bottom >= 0.0 ? t_bottom : t_top;
	float dt = t_max / float(steps);
	float cos_theta = dot(sun, d);
	float phase_r = uniform_phase ? 1.0 / (4.0 * PI) : rayleigh_phase(cos_theta);
	float phase_m = uniform_phase ? 1.0 / (4.0 * PI) : cornette_shanks_phase(p.mie.z, cos_theta);

	vec3 L = vec3(0.0);
	vec3 throughput = vec3(1.0);
	for (int i = 0; i < steps; i++) {
		float t = (float(i) + 0.3) * dt;
		vec3 P = o + t * d;
		float pr = length(P);
		vec3 up = P / pr;
		float mu_s = dot(sun, up);
		Medium m = sample_medium(pr);
		vec3 sample_t = exp(-m.extinction * dt);
		vec3 t_sun = transmittance_to_top(pr, mu_s);
		float shadow = ray_sphere(P, sun, p.radii.x) >= 0.0 ? 0.0 : 1.0;
		vec3 phase_scattering = m.rayleigh_scattering * phase_r + vec3(m.mie_scattering * phase_m);
		vec3 ms = vec3(0.0);
#ifdef USE_MULTISCATTERING
		ms = multiscattering(pr, mu_s);
#endif
		vec3 S = p.sun_color.xyz * (shadow * t_sun * phase_scattering + ms * m.scattering);
		vec3 inv_ext = 1.0 / max(m.extinction, vec3(1e-9));
		L += throughput * (S - S * sample_t) * inv_ext;
		f_ms += throughput * (m.scattering - m.scattering * sample_t) * inv_ext;
		throughput *= sample_t;
	}
	if (add_ground && t_bottom >= 0.0) {
		vec3 P = o + t_bottom * d;
		vec3 up = normalize(P);
		float mu_s = dot(sun, up);
		L += p.sun_color.xyz * transmittance_to_top(p.radii.x, mu_s) * throughput * clamp(mu_s, 0.0, 1.0) * p.albedo.xyz / PI;
	}
	return L;
}
"""

## Aerial perspective along a segment (needs LUT_SAMPLERS with USE_MULTISCATTERING):
## in-scattered light of the sun and the moon (moon.w = moon/sun illuminance ratio) and the
## transmittance. Shared by AerialPerspectiveEffect and the clouds, so both haze alike.
const AERIAL_SEGMENT := """
vec3 light_scattering(vec3 P, float pr, vec3 up, vec3 light, float phase_r, float phase_m, Medium m) {
	float mu_s = dot(light, up);
	float shadow = ray_sphere(P, light, p.radii.x) >= 0.0 ? 0.0 : 1.0;
	vec3 phase_scattering = m.rayleigh_scattering * phase_r + vec3(m.mie_scattering * phase_m);
	return shadow * transmittance_to_top(pr, mu_s) * phase_scattering + multiscattering(pr, mu_s) * m.scattering;
}

void integrate_segment(vec3 o, vec3 d, float t_max, vec3 sun, vec4 moon, int steps, out vec3 L, out vec3 throughput) {
	float dt = t_max / float(steps);
	float cos_theta = dot(sun, d);
	float phase_r = rayleigh_phase(cos_theta);
	float phase_m = cornette_shanks_phase(p.mie.z, cos_theta);
	float cos_moon = dot(moon.xyz, d);
	float moon_phase_r = rayleigh_phase(cos_moon);
	float moon_phase_m = cornette_shanks_phase(p.mie.z, cos_moon);
	L = vec3(0.0);
	throughput = vec3(1.0);
	for (int i = 0; i < steps; i++) {
		vec3 P = o + (float(i) + 0.5) * dt * d;
		float pr = length(P);
		vec3 up = P / pr;
		Medium m = sample_medium(pr);
		vec3 sample_t = exp(-m.extinction * dt);
		vec3 S = light_scattering(P, pr, up, sun, phase_r, phase_m, m);
		if (moon.w > 0.0) {
			S += moon.w * light_scattering(P, pr, up, moon.xyz, moon_phase_r, moon_phase_m, m);
		}
		S *= p.sun_color.xyz;
		L += throughput * (S - S * sample_t) / max(m.extinction, vec3(1e-9));
		throughput *= sample_t;
	}
}
"""

const TRANSMITTANCE := COMMON + """
layout(set = 0, binding = 1, rgba16f) uniform restrict writeonly image2D out_image;

void main() {
	ivec2 id = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = imageSize(out_image);
	if (id.x >= size.x || id.y >= size.y) {
		return;
	}
	vec2 uv = (vec2(id) + 0.5) / vec2(size);
	float r;
	float mu;
	uv_to_transmittance(uv, r, mu);
	vec3 o = vec3(0.0, 0.0, r);
	vec3 d = vec3(sqrt(max(1.0 - mu * mu, 0.0)), 0.0, mu);
	float t_max = ray_sphere(o, d, p.radii.y);
	const int STEPS = 40;
	float dt = max(t_max, 0.0) / float(STEPS);
	vec3 optical_depth = vec3(0.0);
	for (int i = 0; i < STEPS; i++) {
		vec3 P = o + (float(i) + 0.5) * dt * d;
		optical_depth += sample_medium(length(P)).extinction * dt;
	}
	imageStore(out_image, id, vec4(exp(-optical_depth), 1.0));
}
"""

const MULTISCATTERING := COMMON + LUT_SAMPLERS + """
layout(set = 0, binding = 1, rgba16f) uniform restrict writeonly image2D out_image;

void main() {
	ivec2 id = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = imageSize(out_image);
	if (id.x >= size.x || id.y >= size.y) {
		return;
	}
	vec2 uv = (vec2(id) + 0.5) / vec2(size);
	uv = vec2(from_sub_uvs_to_unit(uv.x, float(size.x)), from_sub_uvs_to_unit(uv.y, float(size.y)));
	float cos_sun = uv.x * 2.0 - 1.0;
	float r = p.radii.x + clamp(uv.y + 0.01 / (p.radii.y - p.radii.x), 0.0, 1.0) * (p.radii.y - p.radii.x - 0.01);
	vec3 o = vec3(0.0, 0.0, r);
	vec3 sun = vec3(sqrt(max(1.0 - cos_sun * cos_sun, 0.0)), 0.0, cos_sun);

	// Integrate over the sphere of directions (8 x 8 stratified samples)
	vec3 L = vec3(0.0);
	vec3 f = vec3(0.0);
	for (int i = 0; i < 8; i++) {
		for (int j = 0; j < 8; j++) {
			float theta = 2.0 * PI * (float(i) + 0.5) / 8.0;
			float phi = acos(1.0 - 2.0 * (float(j) + 0.5) / 8.0);
			vec3 d = vec3(cos(theta) * sin(phi), sin(theta) * sin(phi), cos(phi));
			vec3 f_ms;
			L += integrate(o, d, sun, 20, true, true, f_ms) / 64.0;
			f += f_ms / 64.0;
		}
	}
	// Infinite series of higher scattering orders: L * (1 + f + f^2 + ...)
	vec3 psi = L / max(vec3(1.0) - f, vec3(1e-4));
	imageStore(out_image, id, vec4(psi, 1.0));
}
"""

const SKY_VIEW := COMMON + "#define USE_MULTISCATTERING\n" + LUT_SAMPLERS + """
layout(set = 0, binding = 1, rgba32f) uniform restrict writeonly image2D out_image;

void main() {
	ivec2 id = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = imageSize(out_image);
	if (id.x >= size.x || id.y >= size.y) {
		return;
	}
	vec2 uv = (vec2(id) + 0.5) / vec2(size);
	uv = vec2(from_sub_uvs_to_unit(uv.x, float(size.x)), from_sub_uvs_to_unit(uv.y, float(size.y)));
	float r = p.radii.z;
	float bottom = p.radii.x;

	// Non-linear mapping: more resolution near the horizon and towards the sun
	float v_horizon = sqrt(max(r * r - bottom * bottom, 0.0));
	float beta = acos(clamp(v_horizon / r, -1.0, 1.0));
	float zenith_horizon_angle = PI - beta;
	float view_zenith_angle;
	if (uv.y < 0.5) {
		float c = 1.0 - 2.0 * uv.y;
		c = 1.0 - c * c;
		view_zenith_angle = zenith_horizon_angle * c;
	} else {
		float c = uv.y * 2.0 - 1.0;
		view_zenith_angle = zenith_horizon_angle + beta * c * c;
	}
	float light_view_cos = -(uv.x * uv.x * 2.0 - 1.0);

	float vs = sin(view_zenith_angle);
	vec3 d = vec3(vs * light_view_cos, vs * sqrt(max(1.0 - light_view_cos * light_view_cos, 0.0)), cos(view_zenith_angle));
	float cos_sun = p.misc.y;
	vec3 sun = vec3(sqrt(max(1.0 - cos_sun * cos_sun, 0.0)), 0.0, cos_sun);
	vec3 o = vec3(0.0, 0.0, r);
	vec3 f_ms;
	vec3 L = integrate(o, d, sun, 30, false, false, f_ms);
	imageStore(out_image, id, vec4(L, 1.0));
}
"""
