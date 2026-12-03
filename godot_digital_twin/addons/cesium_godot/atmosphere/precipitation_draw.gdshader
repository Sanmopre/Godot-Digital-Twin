// Draws one precipitation particle (see precipitation_particles.gdshader): a camera-facing quad
// stretched along its streak (motion blur) vector, lit by the scene lights and the sky.
// Round when the streak is shorter than the width (snow, slow cameras).
shader_type spatial;
render_mode blend_mix, depth_draw_never, cull_disabled, skip_vertex_transform, shadows_disabled, diffuse_lambert_wrap;

uniform vec4 albedo : source_color = vec4(0.8, 0.85, 0.9, 0.3);
uniform float roughness = 0.3;
uniform float specular = 0.5;
// 0 = soft round edges (snow), 1 = tapered streak (rain)
uniform float taper = 1.0;
// Light passing through the particle from behind (ice and snow scatter it).
uniform float translucency = 0.5;
// Smallest width on screen (pixels): thinner particles are drawn this wide but fainter, so
// distant ones do not flicker below a pixel.
uniform float min_pixels = 1.5;

varying float coverage;

void vertex() {
	vec3 c = (MODELVIEW_MATRIX * vec4(0.0, 0.0, 0.0, 1.0)).xyz;
	float w = length(MODEL_MATRIX[0].xyz);
	vec3 axis = (VIEW_MATRIX * vec4(MODEL_MATRIX[1].xyz, 0.0)).xyz;
	// Widen to at least min_pixels, fading by the same factor
	float pixel = 2.0 * max(-c.z, 0.0) / (PROJECTION_MATRIX[1][1] * VIEWPORT_SIZE.y);
	float min_w = pixel * min_pixels;
	coverage = 1.0;
	if (w > 0.0 && w < min_w) {
		coverage = w / min_w;
		float l = length(axis);
		if (l <= w) {
			coverage *= coverage; // round: area
			axis = vec3(0.0);
		}
		w = min_w;
	}
	vec3 side;
	if (length(axis) <= w || w <= 0.0) {
		side = vec3(w, 0.0, 0.0);
		axis = vec3(0.0, w, 0.0);
	} else {
		vec3 s = cross(axis, c);
		side = length(s) > 1e-6 ? normalize(s) * w : vec3(w, 0.0, 0.0);
	}
	VERTEX = c + side * VERTEX.x + axis * VERTEX.y;
	NORMAL = vec3(0.0, 0.0, 1.0);
	TANGENT = vec3(1.0, 0.0, 0.0);
	BINORMAL = vec3(0.0, 1.0, 0.0);
}

void fragment() {
	vec2 q = UV * 2.0 - 1.0;
	float round_shape = 1.0 - smoothstep(0.4, 1.0, length(q));
	float streak_shape = (1.0 - q.x * q.x) * (1.0 - q.y * q.y);
	ALBEDO = albedo.rgb;
	ALPHA = albedo.a * COLOR.a * coverage * mix(round_shape, streak_shape, taper);
	ROUGHNESS = roughness;
	SPECULAR = specular;
	BACKLIGHT = albedo.rgb * translucency;
}
