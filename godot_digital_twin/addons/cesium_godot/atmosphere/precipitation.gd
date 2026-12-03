class_name Precipitation
extends Node3D
## Rain, hail and snow as particles around every camera (visual only: nothing lands on the
## ground). Created and driven by Atmosphere (its Weather settings); can also be used alone.
##
## Each camera gets two particle boxes centred on it: a dense near one, and a wider one with
## bigger particles that gives the precipitation depth further out. The particles live in a
## space that tiles around the camera, so it can fly anywhere without running out of them.
## The camera's motion through that space comes from its ECEF position (double precision), not
## its engine position, so the floating origin (camera kept at the origin) does not drag the
## precipitation along: flying forward, the drops stream past.
##
## Cameras: the viewport's current camera and every GeoCamera / GeoViewCamera (group
## "geo_cameras") in the same world. Cameras within a metre of each other (multi-channel
## displays of one eyepoint) share a field.

enum Type { NONE, RAIN, HAIL, SNOW }

const PARTICLES_SHADER := preload("precipitation_particles.gdshader")
const DRAW_SHADER := preload("precipitation_draw.gdshader")
## Seconds after which the fall pattern restarts (keeps the shader's float maths precise).
const TIME_WRAP := 1800.0

## Look of each type. Near layer: `box` metres around the camera, `count` particles at full
## intensity; the far layer is `far_scale` times bigger, with particles `far_width` times wider.
const TYPES := {
	Type.RAIN: {
		"fall_speed": 7.5, "speed_variation": 0.2, "width": 0.012, "streak_time": 0.06,
		"color": Color(0.8, 0.84, 0.9, 0.45), "taper": 1.0, "translucency": 0.6, "roughness": 0.15, "specular": 0.7,
		"flutter": 0.0, "flutter_frequency": 0.0,
		"box": 36.0, "count": 30000, "far_scale": 6.0, "far_count": 24000, "far_width": 4.0, "far_alpha": 0.5,
	},
	Type.HAIL: {
		"fall_speed": 18.0, "speed_variation": 0.25, "width": 0.018, "streak_time": 0.015,
		"color": Color(0.93, 0.95, 0.98, 0.95), "taper": 0.3, "translucency": 0.5, "roughness": 0.35, "specular": 0.6,
		"flutter": 0.0, "flutter_frequency": 0.0,
		"box": 36.0, "count": 14000, "far_scale": 6.0, "far_count": 14000, "far_width": 4.0, "far_alpha": 0.6,
	},
	Type.SNOW: {
		"fall_speed": 1.0, "speed_variation": 0.35, "width": 0.05, "streak_time": 0.0,
		"color": Color(0.97, 0.97, 1.0, 0.95), "taper": 0.0, "translucency": 0.8, "roughness": 0.9, "specular": 0.1,
		"flutter": 0.35, "flutter_frequency": 1.4,
		"box": 30.0, "count": 30000, "far_scale": 6.0, "far_count": 30000, "far_width": 4.0, "far_alpha": 0.8,
	},
}

@export var type := Type.NONE:
	set(value):
		if value != type:
			type = value
			_rebuild = true
## 0 = none, 1 = heavy (the fraction of the particles shown).
@export_range(0.0, 1.0) var intensity := 1.0
## Wind speed (m/s) carrying the precipitation.
@export var wind_speed := 0.0
## Direction the wind blows from (degrees clockwise from north, as in weather reports).
@export_range(0.0, 360.0) var wind_from_deg := 0.0
## Multiplies the particle counts (performance / density trade-off).
@export_range(0.1, 2.0) var particle_scale := 1.0:
	set(value):
		if value != particle_scale:
			particle_scale = value
			_rebuild = true
## Used for the camera's ECEF position and the local vertical; found in the tree if unset.
@export var georeference: CesiumGeoreference

var _fields := {} # camera instance id -> _Field
var _time := 0.0
var _rebuild := false


class _Field:
	var camera: Camera3D
	var layers: Array[GPUParticles3D] = []
	var offsets: Array[Vector3] = []
	var last_ecef := PackedFloat64Array()
	var velocity := Vector3.ZERO


func _ready() -> void:
	process_priority = 115 # after the cameras, GeoViews (50) and the atmosphere (110)
	if georeference == null:
		var found := get_tree().root.find_children("*", "CesiumGeoreference", true, false)
		if not found.is_empty():
			georeference = found[0]


func _exit_tree() -> void:
	_clear()


func _process(delta: float) -> void:
	if _rebuild:
		_clear()
		_rebuild = false
	if type == Type.NONE or intensity <= 0.0:
		if not _fields.is_empty():
			_clear()
		return
	_time = fmod(_time + delta, TIME_WRAP)

	# Cameras to cover (one field per eyepoint)
	var cameras: Array[Camera3D] = []
	var main := get_viewport().get_camera_3d()
	if main != null:
		cameras.append(main)
	for node in get_tree().get_nodes_in_group(&"geo_cameras"):
		if node is Camera3D and not cameras.has(node):
			cameras.append(node)
	var used := {}
	var positions: Array[Vector3] = []
	for camera in cameras:
		if not camera.is_inside_tree() or camera.get_world_3d() != get_world_3d():
			continue
		var pos := camera.global_position
		var shared := false
		for p in positions:
			if p.distance_to(pos) < 1.0:
				shared = true
				break
		if shared:
			continue
		positions.append(pos)
		var id := camera.get_instance_id()
		used[id] = true
		if not _fields.has(id):
			_fields[id] = _create_field(camera)
		_update_field(_fields[id], delta)
	for id in _fields.keys():
		if not used.has(id):
			_free_field(_fields[id])
			_fields.erase(id)


func _create_field(camera: Camera3D) -> _Field:
	var field := _Field.new()
	field.camera = camera
	var t: Dictionary = TYPES[type]
	for far in [false, true]:
		var count := int((t.far_count if far else t.count) * particle_scale)
		var particles := GPUParticles3D.new()
		particles.name = "%s%s_%d" % [Type.keys()[type].capitalize(), "Far" if far else "Near", camera.get_instance_id()]
		particles.amount = maxi(count, 1)
		particles.lifetime = TIME_WRAP * 100.0
		particles.explosiveness = 1.0
		particles.local_coords = false
		particles.interpolate = false
		particles.fract_delta = false
		particles.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
		var box := float(t.box) * (float(t.far_scale) if far else 1.0)
		particles.visibility_aabb = AABB(Vector3.ONE * -box, Vector3.ONE * box * 2.0)
		var process := ShaderMaterial.new()
		process.shader = PARTICLES_SHADER
		process.set_shader_parameter(&"box_size", Vector3.ONE * box)
		process.set_shader_parameter(&"width", float(t.width) * (float(t.far_width) if far else 1.0))
		process.set_shader_parameter(&"streak_time", t.streak_time)
		process.set_shader_parameter(&"speed_variation", t.speed_variation)
		process.set_shader_parameter(&"flutter_amplitude", t.flutter)
		process.set_shader_parameter(&"flutter_frequency", t.flutter_frequency)
		process.set_shader_parameter(&"inner_radius", float(t.box) * 0.5 if far else 0.0)
		particles.process_material = process
		var draw := ShaderMaterial.new()
		draw.shader = DRAW_SHADER
		var color: Color = t.color
		if far:
			color.a *= float(t.far_alpha)
		draw.set_shader_parameter(&"albedo", color)
		draw.set_shader_parameter(&"taper", t.taper)
		draw.set_shader_parameter(&"roughness", t.roughness)
		draw.set_shader_parameter(&"specular", t.specular)
		draw.set_shader_parameter(&"translucency", t.translucency)
		var quad := QuadMesh.new()
		quad.material = draw
		particles.draw_pass_1 = quad
		add_child(particles)
		field.layers.append(particles)
		field.offsets.append(Vector3.ZERO)
	return field


func _update_field(field: _Field, delta: float) -> void:
	var camera := field.camera
	var pos := camera.global_position
	var t: Dictionary = TYPES[type]

	# Camera displacement since last frame, in engine axes, from its ECEF position
	var up := Vector3.UP
	var east := Vector3.RIGHT
	var north := Vector3.FORWARD
	var displacement := Vector3.ZERO
	if georeference != null:
		var to_engine := georeference.get_tx_ecef_to_engine().basis
		var e := to_engine.inverse() * pos
		var ecef := PackedFloat64Array([georeference.get_ecef_x() + e.x, georeference.get_ecef_y() + e.y,
				georeference.get_ecef_z() + e.z])
		if field.last_ecef.size() == 3:
			displacement = to_engine * Vector3(ecef[0] - field.last_ecef[0], ecef[1] - field.last_ecef[1],
					ecef[2] - field.last_ecef[2])
		field.last_ecef = ecef
		var lla := GeoViewCamera.ecef_to_lla(ecef[0], ecef[1], ecef[2])
		var lat := deg_to_rad(lla[0])
		var lon := deg_to_rad(lla[1])
		up = (to_engine * Vector3(cos(lat) * cos(lon), cos(lat) * sin(lon), sin(lat))).normalized()
		east = (to_engine * Vector3(-sin(lon), cos(lon), 0.0)).normalized()
		north = (to_engine * Vector3(-sin(lat) * cos(lon), -sin(lat) * sin(lon), cos(lat))).normalized()
	elif field.last_ecef.size() == 3:
		displacement = pos - Vector3(field.last_ecef[0], field.last_ecef[1], field.last_ecef[2])
		field.last_ecef = PackedFloat64Array([pos.x, pos.y, pos.z])
	else:
		field.last_ecef = PackedFloat64Array([pos.x, pos.y, pos.z])
	if delta > 0.0:
		field.velocity = field.velocity.lerp(displacement / delta, clampf(delta * 10.0, 0.0, 1.0))

	# Wind blows from `wind_from_deg`, towards the opposite direction
	var from := deg_to_rad(wind_from_deg)
	var wind := -(east * sin(from) + north * cos(from)) * wind_speed
	var fall_velocity := -up * float(t.fall_speed) + wind

	for i in field.layers.size():
		var particles := field.layers[i]
		var material := particles.process_material as ShaderMaterial
		var box: Vector3 = material.get_shader_parameter(&"box_size")
		var o := field.offsets[i] + displacement
		o = Vector3(fposmod(o.x, box.x), fposmod(o.y, box.y), fposmod(o.z, box.z))
		field.offsets[i] = o
		particles.global_position = pos
		material.set_shader_parameter(&"center", pos)
		material.set_shader_parameter(&"offset", o)
		material.set_shader_parameter(&"fall_time", _time)
		material.set_shader_parameter(&"fall_velocity", fall_velocity)
		material.set_shader_parameter(&"camera_velocity", field.velocity)
		material.set_shader_parameter(&"up", up)
		material.set_shader_parameter(&"density", intensity)


func _free_field(field: _Field) -> void:
	for particles in field.layers:
		particles.queue_free()


func _clear() -> void:
	for id in _fields:
		_free_field(_fields[id])
	_fields.clear()
