@tool
class_name VolumetricCloudsEffect
extends CompositorEffect
## Volumetric clouds as a compositor effect (post-transparent). Created and fed every frame
## by the VolumetricClouds node; runs after AerialPerspectiveEffect, so the terrain behind
## the clouds is already hazed and the clouds carry their own haze.
## Post-transparent so that translucent tile materials (glTF BLEND, e.g. water) are drawn
## before the clouds and stay behind them; they write no depth, so the clouds' depth cut
## uses the opaque surface under them (the seabed or the ground sphere).
##
## Pass 1 (cloud_shaders.gd MARCH) ray-marches at reduced resolution into a raw buffer;
## pass 2 (RESOLVE) filters it spatially and accumulates it over time into a ping-pong pair
## of history buffers; pass 3 (COMPOSITE) blends the result over the scene at full
## resolution, cut by the scene depth.
##
## Several viewports (GeoViewCamera multi-view) share this effect: the temporal history, the
## previous camera and the buffers are kept per viewport (per RenderSceneBuffersRD), so each
## view accumulates only its own frames.

const CloudShaders := preload("cloud_shaders.gd")

## Fed by VolumetricClouds (main thread) every frame.
## Cloud parameters after the four camera matrices (see CloudParams in cloud_shaders.gd).
var parameter_tail := PackedFloat32Array()
## Engine -> ECEF rotation and the georeference origin in ECEF (metres, double precision).
var engine_to_ecef := Basis()
var origin_ecef := PackedFloat64Array([0.0, 0.0, 0.0])
var resolution_divider := 2
## 0..1 weight of the history (0 disables temporal accumulation).
var accumulation := 0.8
var reset_history := true
## Atmosphere and noise resources (RenderingDevice RIDs).
var atmosphere_params := RID()
var transmittance_lut := RID()
var multiscattering_lut := RID()
var sky_view_lut := RID()
var sky_view_moon_lut := RID()
var lut_sampler := RID()
var noise_large := RID()
var noise_medium := RID()
var noise_small := RID()
var noise_xl := RID()
var height_gradient := RID()
var active := false

var _rd: RenderingDevice
var _failed := false
var _shaders := {}
var _pipelines := {}
var _linear_clamp := RID()
var _linear_repeat := RID()
var _nearest := RID()
var _frame := 0
# Per-viewport state: RenderSceneBuffersRD instance id -> ViewState
var _views := {}
# Views not rendered for this many callbacks are freed (viewport removed or disabled)
const VIEW_TIMEOUT := 600


class ViewState:
	var params_buffer := RID()
	var composite_buffer := RID()
	var color := [RID(), RID()]
	var data := [RID(), RID()]
	var raw_color := RID()
	var raw_data := RID()
	var size := Vector2i.ZERO
	var ping := 0
	var last_used := 0
	var reset := true
	# Previous frame's camera, for reprojection: ECEF rotation and position (double), projection
	var prev_cam_rotation_ecef := Basis()
	var prev_cam_ecef := PackedFloat64Array([0.0, 0.0, 0.0])
	var prev_projection := Projection()
	var has_prev := false

	func rids() -> Array[RID]:
		return [color[0], color[1], data[0], data[1], raw_color, raw_data, params_buffer, composite_buffer]


func _init() -> void:
	effect_callback_type = EFFECT_CALLBACK_TYPE_POST_TRANSPARENT
	access_resolved_color = true
	access_resolved_depth = true


func _notification(what: int) -> void:
	if what == NOTIFICATION_PREDELETE and _rd != null:
		# No method calls on self here: the script instance is already being torn down
		for key in _views:
			for rid in _views[key].rids():
				if rid.is_valid():
					_rd.free_rid(rid)
		for rid in [_linear_clamp, _linear_repeat, _nearest]:
			if rid.is_valid():
				_rd.free_rid(rid)
		for key in _pipelines:
			_rd.free_rid(_pipelines[key])
		for key in _shaders:
			_rd.free_rid(_shaders[key])


func _ensure_pipelines() -> bool:
	if _failed:
		return false
	if not _pipelines.is_empty():
		return true
	_rd = RenderingServer.get_rendering_device()
	if _rd == null:
		_failed = true
		return false
	var sources := {&"march": CloudShaders.MARCH, &"resolve": CloudShaders.RESOLVE, &"composite": CloudShaders.COMPOSITE}
	for key in sources:
		var source := RDShaderSource.new()
		source.language = RenderingDevice.SHADER_LANGUAGE_GLSL
		source.source_compute = sources[key]
		var spirv := _rd.shader_compile_spirv_from_source(source)
		if spirv.compile_error_compute != "":
			push_error("VolumetricCloudsEffect: %s shader failed to compile:\n%s" % [key, spirv.compile_error_compute])
			_failed = true
			return false
		_shaders[key] = _rd.shader_create_from_spirv(spirv, "clouds_" + key)
		_pipelines[key] = _rd.compute_pipeline_create(_shaders[key])
	var s := RDSamplerState.new()
	s.mag_filter = RenderingDevice.SAMPLER_FILTER_LINEAR
	s.min_filter = RenderingDevice.SAMPLER_FILTER_LINEAR
	s.repeat_u = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE
	s.repeat_v = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE
	_linear_clamp = _rd.sampler_create(s)
	s.repeat_u = RenderingDevice.SAMPLER_REPEAT_MODE_REPEAT
	s.repeat_v = RenderingDevice.SAMPLER_REPEAT_MODE_REPEAT
	s.repeat_w = RenderingDevice.SAMPLER_REPEAT_MODE_REPEAT
	_linear_repeat = _rd.sampler_create(s)
	var n := RDSamplerState.new()
	_nearest = _rd.sampler_create(n)
	return true


## The state of the viewport being rendered; frees the states of viewports gone for a while.
func _view_state(buffers: RenderSceneBuffersRD) -> ViewState:
	var key := buffers.get_instance_id()
	var view: ViewState = _views.get(key)
	if view == null:
		view = ViewState.new()
		view.params_buffer = _rd.storage_buffer_create(128 * 4)
		view.composite_buffer = _rd.storage_buffer_create(20 * 4)
		_views[key] = view
	view.last_used = _frame
	for other in _views.keys():
		if _frame - _views[other].last_used > VIEW_TIMEOUT:
			for rid in _views[other].rids():
				if rid.is_valid():
					_rd.free_rid(rid)
			_views.erase(other)
	return view


func _free_targets(view: ViewState) -> void:
	for i in 2:
		for rid in [view.color[i], view.data[i]]:
			if rid.is_valid():
				_rd.free_rid(rid)
		view.color[i] = RID()
		view.data[i] = RID()
	for rid in [view.raw_color, view.raw_data]:
		if rid.is_valid():
			_rd.free_rid(rid)
	view.raw_color = RID()
	view.raw_data = RID()


func _ensure_targets(view: ViewState, size: Vector2i) -> void:
	if size == view.size and view.color[0].is_valid():
		return
	_free_targets(view)
	view.size = size
	for i in 2:
		view.color[i] = _create_target(size, RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT)
		view.data[i] = _create_target(size, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT)
	view.raw_color = _create_target(size, RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT)
	view.raw_data = _create_target(size, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT)
	view.reset = true


func _create_target(size: Vector2i, data_format: int) -> RID:
	var f := RDTextureFormat.new()
	f.width = size.x
	f.height = size.y
	f.format = data_format
	f.usage_bits = RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT | RenderingDevice.TEXTURE_USAGE_STORAGE_BIT \
			| RenderingDevice.TEXTURE_USAGE_CAN_UPDATE_BIT
	return _rd.texture_create(f, RDTextureView.new())


func _resources_ready() -> bool:
	for rid in [atmosphere_params, transmittance_lut, multiscattering_lut, sky_view_lut, sky_view_moon_lut,
			lut_sampler, noise_large, noise_medium, noise_small, noise_xl, height_gradient]:
		if not rid.is_valid():
			return false
	return parameter_tail.size() > 0


func _render_callback(callback_type: int, render_data: RenderData) -> void:
	if callback_type != effect_callback_type or not active or not _resources_ready():
		return
	if not _ensure_pipelines():
		return
	var buffers := render_data.get_render_scene_buffers() as RenderSceneBuffersRD
	var scene_data := render_data.get_render_scene_data() as RenderSceneDataRD
	if buffers == null or scene_data == null:
		return
	var full := buffers.get_internal_size()
	if full.x == 0 or full.y == 0:
		return
	var divider := maxi(resolution_divider, 1)
	var low := Vector2i(ceili(float(full.x) / divider), ceili(float(full.y) / divider))
	_frame += 1
	if reset_history:
		# Camera jump: every viewport starts over
		reset_history = false
		for key in _views:
			_views[key].reset = true
	var state := _view_state(buffers)
	_ensure_targets(state, low)

	var cam := scene_data.get_cam_transform()
	var projection := scene_data.get_cam_projection()
	var inv_projection := projection.inverse()

	# Reprojection: engine point now -> ECEF -> previous camera -> previous clip space.
	# The translation between the frames is formed in double precision (GDScript float).
	var cam_rotation_ecef := engine_to_ecef * cam.basis
	var cam_offset := engine_to_ecef * cam.origin
	var cam_ecef := PackedFloat64Array([origin_ecef[0] + cam_offset.x, origin_ecef[1] + cam_offset.y, origin_ecef[2] + cam_offset.z])
	var engine_to_prev_clip := Projection()
	var history := accumulation if (state.has_prev and not state.reset) else 0.0
	if state.has_prev:
		var prev_inv := state.prev_cam_rotation_ecef.transposed()
		var delta := Vector3(origin_ecef[0] - state.prev_cam_ecef[0], origin_ecef[1] - state.prev_cam_ecef[1], origin_ecef[2] - state.prev_cam_ecef[2])
		var engine_to_prev_view := Transform3D(prev_inv * engine_to_ecef, prev_inv * delta)
		engine_to_prev_clip = state.prev_projection * Projection(engine_to_prev_view)
	state.prev_cam_rotation_ecef = cam_rotation_ecef
	state.prev_cam_ecef = cam_ecef
	state.prev_projection = projection
	state.has_prev = true
	state.reset = false

	var params := PackedFloat32Array()
	_append_projection(params, inv_projection)
	_append_projection(params, Projection(cam))
	_append_projection(params, engine_to_prev_clip)
	_append_projection(params, Projection(Transform3D(engine_to_ecef, Vector3.ZERO)))
	var tail := parameter_tail.duplicate()
	# Patch the per-frame fields of the tail (see VolumetricClouds._pack_tail for the layout)
	tail[43] = float(_frame)        # sun.w
	tail[49] = history              # display.y
	tail[52] = float(low.x)         # sizes
	tail[53] = float(low.y)
	tail[54] = float(full.x)
	tail[55] = float(full.y)
	params.append_array(tail)
	var bytes := params.to_byte_array()
	_rd.buffer_update(state.params_buffer, 0, bytes.size(), bytes)

	var view := 0 # multiview not supported yet: the first view only
	var current := state.ping
	var previous := 1 - state.ping
	state.ping = previous

	var march_uniforms: Array[RDUniform] = [
		_u(RenderingDevice.UNIFORM_TYPE_STORAGE_BUFFER, 0, [atmosphere_params]),
		_u(RenderingDevice.UNIFORM_TYPE_IMAGE, 1, [state.raw_color]),
		_u(RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 2, [lut_sampler, transmittance_lut]),
		_u(RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 3, [lut_sampler, multiscattering_lut]),
		_u(RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 4, [_nearest, buffers.get_depth_layer(view)]),
		_u(RenderingDevice.UNIFORM_TYPE_STORAGE_BUFFER, 5, [state.params_buffer]),
		_u(RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 6, [_linear_repeat, noise_large]),
		_u(RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 7, [_linear_repeat, noise_medium]),
		_u(RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 8, [_linear_repeat, noise_small]),
		_u(RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 9, [_linear_repeat, noise_xl]),
		_u(RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 10, [_linear_clamp, height_gradient]),
		_u(RenderingDevice.UNIFORM_TYPE_IMAGE, 13, [state.raw_data]),
		_u(RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 14, [lut_sampler, sky_view_lut]),
		_u(RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 15, [lut_sampler, sky_view_moon_lut]),
	]
	_dispatch(&"march", march_uniforms, low)

	var resolve_uniforms: Array[RDUniform] = [
		_u(RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, [_nearest, state.raw_color]),
		_u(RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, [_nearest, state.raw_data]),
		_u(RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 2, [_linear_clamp, state.color[previous]]),
		_u(RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 3, [_nearest, state.data[previous]]),
		_u(RenderingDevice.UNIFORM_TYPE_IMAGE, 4, [state.color[current]]),
		_u(RenderingDevice.UNIFORM_TYPE_STORAGE_BUFFER, 5, [state.params_buffer]),
		_u(RenderingDevice.UNIFORM_TYPE_IMAGE, 6, [state.data[current]]),
	]
	_dispatch(&"resolve", resolve_uniforms, low)

	var composite := PackedFloat32Array()
	_append_projection(composite, inv_projection)
	composite.append_array([float(full.x), float(full.y), 0.0, 0.0])
	var cbytes := composite.to_byte_array()
	_rd.buffer_update(state.composite_buffer, 0, cbytes.size(), cbytes)
	var composite_uniforms: Array[RDUniform] = [
		_u(RenderingDevice.UNIFORM_TYPE_IMAGE, 0, [buffers.get_color_layer(view)]),
		_u(RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, [_linear_clamp, state.color[current]]),
		_u(RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 2, [_nearest, state.data[current]]),
		_u(RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 3, [_nearest, buffers.get_depth_layer(view)]),
		_u(RenderingDevice.UNIFORM_TYPE_STORAGE_BUFFER, 4, [state.composite_buffer]),
	]
	_dispatch(&"composite", composite_uniforms, full)


func _dispatch(key: StringName, uniforms: Array[RDUniform], size: Vector2i) -> void:
	var uniform_set := UniformSetCacheRD.get_cache(_shaders[key], 0, uniforms)
	var list := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(list, _pipelines[key])
	_rd.compute_list_bind_uniform_set(list, uniform_set, 0)
	_rd.compute_list_dispatch(list, ceili(size.x / 8.0), ceili(size.y / 8.0), 1)
	_rd.compute_list_end()


static func _append_projection(out: PackedFloat32Array, m: Projection) -> void:
	for c in 4:
		var column: Vector4 = m[c]
		out.append_array([column.x, column.y, column.z, column.w])


static func _u(type: int, binding: int, ids: Array) -> RDUniform:
	var u := RDUniform.new()
	u.uniform_type = type
	u.binding = binding
	for id in ids:
		u.add_id(id)
	return u
