// Precipitation particles: a box of drops / hailstones / flakes that tiles space around a camera.
//
// Each particle has a fixed random place in a box; it falls with the (wind-carried) fall velocity
// and the box wraps around the camera, so the field looks endless and the camera moves through
// it: `offset` is the camera's displacement in the world (from its ECEF position, so the floating
// origin does not drag the field along). The draw shader (precipitation_draw.gdshader) reads the
// transform written here: basis x = width, basis y = streak (motion blur) vector.
shader_type particles;
render_mode disable_force, disable_velocity;

uniform vec3 center;            // camera position (engine)
uniform vec3 box_size = vec3(40.0);
uniform vec3 offset;            // camera displacement since start, wrapped to the box (engine axes)
uniform float fall_time;        // seconds since start (wrapped every few minutes)
uniform vec3 fall_velocity;     // engine m/s: down * fall speed + wind
uniform vec3 camera_velocity;   // engine m/s
uniform float speed_variation = 0.25;
uniform vec3 up = vec3(0.0, 1.0, 0.0);
uniform float flutter_amplitude = 0.0; // metres (snow)
uniform float flutter_frequency = 1.0; // rad/s
uniform float width = 0.01;     // metres
uniform float streak_time = 0.0; // seconds of motion blur
uniform float density = 1.0;    // fraction of the particles shown (intensity)
uniform float inner_radius = 0.0; // particles closer than this fade out (a nearer layer covers them)

float hash(uint x) {
	x ^= x >> 16u;
	x *= 0x7feb352du;
	x ^= x >> 15u;
	x *= 0x846ca68bu;
	x ^= x >> 16u;
	return float(x) / 4294967295.0;
}

void place(uint index, out mat4 xform, out vec4 color) {
	vec3 r = vec3(hash(index * 6u + 1u), hash(index * 6u + 2u), hash(index * 6u + 3u));
	float k = hash(index * 6u + 4u);
	vec3 v = fall_velocity * (1.0 + (k * 2.0 - 1.0) * speed_variation);
	vec3 p = r * box_size + v * fall_time - offset;
	if (flutter_amplitude > 0.0) {
		// Snow: each flake swings on its own horizontal circle
		vec3 side = normalize(cross(up, abs(up.x) < 0.9 ? vec3(1.0, 0.0, 0.0) : vec3(0.0, 0.0, 1.0)));
		vec3 side2 = cross(up, side);
		float phase = k * 37.7 + r.x * 6.283;
		float w = flutter_frequency * (0.7 + 0.6 * r.y);
		float a = fall_time * w + phase;
		p += (side * sin(a) + side2 * cos(a * 0.83 + r.z * 6.283)) * flutter_amplitude;
		v += (side * cos(a) - side2 * 0.83 * sin(a * 0.83 + r.z * 6.283)) * flutter_amplitude * w;
	}
	p = mod(p, box_size) - 0.5 * box_size;

	// Fade towards the edge of the box (a sphere: hides its shape and the wrap) and right at the camera
	float d = length(p);
	float fade = 1.0 - smoothstep(0.35, 0.5, d / min(min(box_size.x, box_size.y), box_size.z));
	fade *= smoothstep(0.15, 0.6, d);
	if (inner_radius > 0.0) {
		fade *= smoothstep(inner_radius * 0.6, inner_radius, d);
	}
	float shown = step(hash(index * 6u + 5u), density) * step(0.001, fade);

	vec3 streak = (v - camera_velocity) * streak_time;
	xform = mat4(vec4(width * shown, 0.0, 0.0, 0.0), vec4(streak * shown, 0.0),
			vec4(0.0, 0.0, 1.0, 0.0), vec4(center + p, 1.0));
	color = vec4(1.0, 1.0, 1.0, fade);
}

void start() {
	place(INDEX, TRANSFORM, COLOR);
}

void process() {
	place(INDEX, TRANSFORM, COLOR);
}
