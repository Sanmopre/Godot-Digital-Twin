@tool
class_name AerialPerspectiveEffect
extends CompositorEffect
## Aerial perspective: the atmosphere between the camera and every opaque surface.
## color = color * transmittance + in-scattered light, ray-marched per pixel from the
## depth buffer with the Atmosphere node's LUTs. Sky pixels (depth = 0, reversed Z)
## are left alone: the sky shader already contains the atmosphere.
##
## Created and fed by Atmosphere (atmosphere.gd); runs before transparent objects.

const LutShaders := preload("atmosphere_lut_shaders.gd")

const SHADER := LutShaders.COMMON + "#define USE_MULTISCATTERING\n" + LutShaders.LUT_SAMPLERS + LutShaders.AERIAL_SEGMENT + """
layout(set = 0, binding = 1, rgba16f) uniform restrict image2D color_image;
layout(set = 0, binding = 4) uniform sampler2D depth_texture;
layout(set = 0, binding = 5, std430) restrict readonly buffer View {
	mat4 inv_projection;
	mat4 cam_to_world;  // engine space, metres
	vec4 sun;           // xyz engine-space direction to the sun, w luminance scale
	vec4 settings;      // x max steps, y km per engine metre, z strength, w camera radius (km)
	vec4 moon;          // xyz engine-space direction to the moon, w moon/sun illuminance ratio
} v;

// In-scattering and transmittance along a segment (km, atmosphere frame).
void main() {
	ivec2 id = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = imageSize(color_image);
	if (id.x >= size.x || id.y >= size.y) {
		return;
	}
	vec2 uv = (vec2(id) + 0.5) / vec2(size);
	float depth = textureLod(depth_texture, uv, 0.0).r;
	if (depth <= 0.0) {
		return; // sky (reversed Z)
	}
	vec4 view_pos = v.inv_projection * vec4(uv * 2.0 - 1.0, depth, 1.0);
	view_pos.xyz /= view_pos.w;
	vec3 world = (v.cam_to_world * vec4(view_pos.xyz, 1.0)).xyz;
	vec3 cam = v.cam_to_world[3].xyz;
	vec3 delta = (world - cam) * v.settings.y;
	float dist = length(delta);
	if (dist <= 1e-6) {
		return;
	}
	// Atmosphere frame: planet centre at the origin, camera above it on +Y (local frame).
	// The real camera radius (the parameter buffer's is clamped inside the atmosphere for the LUTs).
	vec3 o = vec3(0.0, v.settings.w, 0.0) + cam * v.settings.y;
	vec3 dir = delta / dist;
	if (dot(o, o) > p.radii.y * p.radii.y) {
		// Camera above the atmosphere: only the part of the segment inside it counts
		float t_enter = ray_sphere(o, dir, p.radii.y);
		if (t_enter < 0.0 || t_enter >= dist) {
			return;
		}
		o += dir * t_enter;
		dist -= t_enter;
	}
	int steps = clamp(int(ceil(dist / 3.0)) + 3, 4, int(v.settings.x));
	vec3 L;
	vec3 T;
	integrate_segment(o, dir, dist, normalize(v.sun.xyz), vec4(normalize(v.moon.xyz), v.moon.w), steps, L, T);
	T = mix(vec3(1.0), T, v.settings.z);
	vec4 c = imageLoad(color_image, id);
	c.rgb = c.rgb * T + L * v.sun.w * v.settings.z;
	imageStore(color_image, id, c);
}
"""

## Set by Atmosphere every frame.
var params_buffer := RID()
var transmittance_lut := RID()
var multiscattering_lut := RID()
var lut_sampler := RID()
var sun_direction := Vector3.UP
var moon_direction := Vector3.DOWN
var moon_illuminance_ratio := 0.0
var luminance_scale := PI
## 0 = no aerial perspective, 1 = physical.
var strength := 1.0
var max_steps := 16
var camera_radius_km := 6361.0

var _rd: RenderingDevice
var _shader := RID()
var _pipeline := RID()
var _depth_sampler := RID()
var _view_buffer := RID()
var _failed := false


func _init() -> void:
	effect_callback_type = EFFECT_CALLBACK_TYPE_PRE_TRANSPARENT
	access_resolved_color = true
	access_resolved_depth = true


func _notification(what: int) -> void:
	if what == NOTIFICATION_PREDELETE and _rd != null:
		for rid in [_pipeline, _shader, _depth_sampler, _view_buffer]:
			if rid.is_valid():
				_rd.free_rid(rid)


func _ensure_pipeline() -> bool:
	if _pipeline.is_valid():
		return true
	if _failed:
		return false
	_rd = RenderingServer.get_rendering_device()
	if _rd == null:
		_failed = true
		return false
	var source := RDShaderSource.new()
	source.language = RenderingDevice.SHADER_LANGUAGE_GLSL
	source.source_compute = SHADER
	var spirv := _rd.shader_compile_spirv_from_source(source)
	if spirv.compile_error_compute != "":
		push_error("AerialPerspectiveEffect: shader failed to compile:\n" + spirv.compile_error_compute)
		_failed = true
		return false
	_shader = _rd.shader_create_from_spirv(spirv, "atmosphere_aerial_perspective")
	_pipeline = _rd.compute_pipeline_create(_shader)
	var sampler_state := RDSamplerState.new()
	sampler_state.mag_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	sampler_state.min_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	_depth_sampler = _rd.sampler_create(sampler_state)
	_view_buffer = _rd.storage_buffer_create(48 * 4)
	return true


func _render_callback(callback_type: int, render_data: RenderData) -> void:
	if callback_type != effect_callback_type or strength <= 0.0:
		return
	if not (params_buffer.is_valid() and transmittance_lut.is_valid() and multiscattering_lut.is_valid()):
		return
	if not _ensure_pipeline():
		return
	var buffers := render_data.get_render_scene_buffers() as RenderSceneBuffersRD
	var scene_data := render_data.get_render_scene_data() as RenderSceneDataRD
	if buffers == null or scene_data == null:
		return
	var size := buffers.get_internal_size()
	if size.x == 0 or size.y == 0:
		return

	var cam := scene_data.get_cam_transform()
	for view in buffers.get_view_count():
		var inv_projection := scene_data.get_view_projection(view).inverse()
		var data := PackedFloat32Array()
		for c in 4:
			var column: Vector4 = inv_projection[c]
			data.append_array([column.x, column.y, column.z, column.w])
		var b := cam.basis
		data.append_array([b.x.x, b.x.y, b.x.z, 0.0, b.y.x, b.y.y, b.y.z, 0.0, b.z.x, b.z.y, b.z.z, 0.0,
				cam.origin.x, cam.origin.y, cam.origin.z, 1.0])
		data.append_array([sun_direction.x, sun_direction.y, sun_direction.z, luminance_scale,
				float(max_steps), 0.001, strength, camera_radius_km,
				moon_direction.x, moon_direction.y, moon_direction.z, moon_illuminance_ratio])
		var bytes := data.to_byte_array()
		_rd.buffer_update(_view_buffer, 0, bytes.size(), bytes)

		var uniforms: Array[RDUniform] = [
			_uniform(RenderingDevice.UNIFORM_TYPE_STORAGE_BUFFER, 0, [params_buffer]),
			_uniform(RenderingDevice.UNIFORM_TYPE_IMAGE, 1, [buffers.get_color_layer(view)]),
			_uniform(RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 2, [lut_sampler, transmittance_lut]),
			_uniform(RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 3, [lut_sampler, multiscattering_lut]),
			_uniform(RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 4, [_depth_sampler, buffers.get_depth_layer(view)]),
			_uniform(RenderingDevice.UNIFORM_TYPE_STORAGE_BUFFER, 5, [_view_buffer]),
		]
		var uniform_set := UniformSetCacheRD.get_cache(_shader, 0, uniforms)
		var list := _rd.compute_list_begin()
		_rd.compute_list_bind_compute_pipeline(list, _pipeline)
		_rd.compute_list_bind_uniform_set(list, uniform_set, 0)
		_rd.compute_list_dispatch(list, ceili(size.x / 8.0), ceili(size.y / 8.0), 1)
		_rd.compute_list_end()


static func _uniform(type: int, binding: int, ids: Array) -> RDUniform:
	var u := RDUniform.new()
	u.uniform_type = type
	u.binding = binding
	for id in ids:
		u.add_id(id)
	return u
