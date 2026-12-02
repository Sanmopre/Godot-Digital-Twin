class_name GeoCamera
extends Camera3D
## Floating-origin camera for georeferenced tilesets.
##
## The camera always stays at the engine origin (0, 0, 0). Its position is kept as
## latitude / longitude / height in 64-bit floats, and moving it moves the
## CesiumGeoreference origin instead, so tiles near the camera always have small,
## precise coordinates. With the georeference in the Local Horizontal frame (the
## default), +Y is "up" at the camera: this is what the Atmosphere sky expects.
##
## Every frame it also feeds the camera to the tilesets (Cesium3DTileset.update_tileset).
##
## Built-in free-fly controls (can be turned off with `fly_controls`):
##   hold the right mouse button and move the mouse to look around;
##   WASD moves, Q/E goes down/up, Shift is faster, the mouse wheel changes speed.
## Time keys (with a CelestialClock in the scene, `time_keys`):
##   PgUp / PgDn = +-1 hour, Home = toggle time-lapse (x1800).
##
## Driving it from code: set_lla(), set_view(), move_local(), or set the exported
## latitude / longitude / height / heading / pitch and call apply_now().

signal moved

@export var georeference: CesiumGeoreference
## Tilesets to update. Empty = every Cesium3DTileset child of the georeference.
@export var tilesets: Array[Cesium3DTileset] = []

@export_group("Position")
@export var latitude := 43.2630
@export var longitude := -2.9350
## Metres above the WGS84 ellipsoid.
@export var height := 1500.0
## Degrees clockwise from north.
@export var heading := 0.0
## Degrees, negative looks down.
@export_range(-89.0, 89.0) var pitch := -35.0

@export_group("Controls")
## Built-in mouse + keyboard free-fly controls.
@export var fly_controls := true
## PgUp / PgDn / Home change the CelestialClock time.
@export var time_keys := true
@export var mouse_sensitivity := 0.2
@export var speed_factor := 1.0

@export_group("Clip planes")
## Set near/far from the altitude: far reaches the horizon plus terrain up to
## `max_terrain_height` beyond it; near grows with altitude. Off = use near/far as set.
@export var auto_clip_planes := true
@export var max_terrain_height := 9000.0

@export_group("Lighting")
## Optional. Without a CelestialLights node in the scene, this light is aimed from a
## fixed south-west direction, 50 degrees up (the engine frame turns as the camera
## moves, so a static light would drift).
@export var fallback_sun_light: DirectionalLight3D

const WGS84_A := 6378137.0
const WGS84_E2 := 0.00669437999014


func _init() -> void:
	# Defaults suited to the globe; values saved in the scene override them
	near = 1.0
	far = 3.0e6


func _ready() -> void:
	if tilesets.is_empty() and georeference != null:
		for child in georeference.find_children("*", "Cesium3DTileset", true, false):
			tilesets.append(child)
	apply_now()


## Re-applies the position and view at once (after changing the exported values from code).
func apply_now() -> void:
	_apply_position()
	_apply_orientation()
	_orient_fallback_sun()
	_update_tilesets()


## Moves the camera to latitude / longitude (degrees) and height (metres).
func set_lla(lat: float, lon: float, h: float) -> void:
	latitude = clampf(lat, -89.9, 89.9)
	longitude = wrapf(lon, -180.0, 180.0)
	height = h
	_apply_position()
	moved.emit()


## Sets heading (degrees clockwise from north) and pitch (degrees, negative = down).
func set_view(new_heading: float, new_pitch: float) -> void:
	heading = fposmod(new_heading, 360.0)
	pitch = clampf(new_pitch, -89.0, 89.0)
	_apply_orientation()


## Moves by `step` metres: x = right, y = up, z = forward (horizontal, along the heading).
func move_local(step: Vector3) -> void:
	var h := deg_to_rad(heading)
	var north := step.z * cos(h) - step.x * sin(h)
	var east := step.z * sin(h) + step.x * cos(h)
	var lat := deg_to_rad(latitude)
	var sin_lat := sin(lat)
	var w := sqrt(1.0 - WGS84_E2 * sin_lat * sin_lat)
	var radius_n := WGS84_A / w # prime vertical
	var radius_m := WGS84_A * (1.0 - WGS84_E2) / (w * w * w) # meridian
	set_lla(latitude + rad_to_deg(north / (radius_m + height)),
			longitude + rad_to_deg(east / ((radius_n + height) * cos(lat))),
			height + step.y)


## East, North, Up at the camera, in engine space.
func get_enu_basis() -> Array[Vector3]:
	var lat := deg_to_rad(latitude)
	var lon := deg_to_rad(longitude)
	var east := Vector3(-sin(lon), cos(lon), 0.0)
	var north := Vector3(-sin(lat) * cos(lon), -sin(lat) * sin(lon), cos(lat))
	var up := Vector3(cos(lat) * cos(lon), cos(lat) * sin(lon), sin(lat))
	return [_ecef_dir_to_engine(east), _ecef_dir_to_engine(north), _ecef_dir_to_engine(up)]


func _unhandled_input(event: InputEvent) -> void:
	if fly_controls:
		if event is InputEventMouseMotion and Input.is_mouse_button_pressed(MOUSE_BUTTON_RIGHT):
			heading = fposmod(heading + event.relative.x * mouse_sensitivity, 360.0)
			pitch = clampf(pitch - event.relative.y * mouse_sensitivity, -89.0, 89.0)
		elif event is InputEventMouseButton and event.pressed:
			if event.button_index == MOUSE_BUTTON_WHEEL_UP:
				speed_factor = minf(speed_factor * 1.25, 100.0)
			elif event.button_index == MOUSE_BUTTON_WHEEL_DOWN:
				speed_factor = maxf(speed_factor / 1.25, 0.01)
	if time_keys and event is InputEventKey and event.pressed and not event.echo:
		var clock := get_tree().get_first_node_in_group(&"celestial_clock") as CelestialClock
		if clock != null:
			match event.keycode:
				KEY_PAGEUP: clock.add_hours(1.0)
				KEY_PAGEDOWN: clock.add_hours(-1.0)
				KEY_HOME: clock.time_scale = 1800.0 if clock.time_scale < 2.0 else 1.0


func _process(delta: float) -> void:
	if fly_controls:
		var move := Vector3.ZERO # x = right, y = up, z = forward
		if Input.is_key_pressed(KEY_W): move.z += 1
		if Input.is_key_pressed(KEY_S): move.z -= 1
		if Input.is_key_pressed(KEY_D): move.x += 1
		if Input.is_key_pressed(KEY_A): move.x -= 1
		if Input.is_key_pressed(KEY_E): move.y += 1
		if Input.is_key_pressed(KEY_Q): move.y -= 1
		if move != Vector3.ZERO:
			# Speed scales with height so both street level and continent views work
			var speed := clampf(absf(height) * 0.8, 15.0, 400000.0) * speed_factor
			if Input.is_key_pressed(KEY_SHIFT):
				speed *= 5.0
			move_local(move.normalized() * speed * delta)
	# The engine frame turns with the origin: re-derive the orientation every frame
	_apply_orientation()
	_orient_fallback_sun()
	_update_tilesets()


func _apply_position() -> void:
	if georeference == null:
		return
	# One call: re-places the tiles once and re-orients the local East-Up-South frame
	georeference.set_origin_lla(latitude, longitude, height)
	if auto_clip_planes:
		_update_clip_planes()


func _update_clip_planes() -> void:
	const R := 6371000.0
	var h := maxf(height, 1.0)
	# Distance to the horizon, plus how far away a peak of max_terrain_height still shows above it
	var horizon := sqrt(h * (2.0 * R + h)) + sqrt(2.0 * R * maxf(max_terrain_height, 0.0))
	far = maxf(horizon * 1.05, 20000.0)
	near = clampf(h * 0.0007, 0.5, 200.0)


func _ecef_dir_to_engine(v: Vector3) -> Vector3:
	if georeference == null:
		return v
	return georeference.get_tx_ecef_to_engine().basis * v


func _apply_orientation() -> void:
	var enu := get_enu_basis()
	var h := deg_to_rad(heading)
	var p := deg_to_rad(pitch)
	var horizontal: Vector3 = enu[0] * sin(h) + enu[1] * cos(h)
	var forward: Vector3 = (horizontal * cos(p) + enu[2] * sin(p)).normalized()
	var right: Vector3 = forward.cross(enu[2]).normalized()
	var up: Vector3 = right.cross(forward).normalized()
	global_transform = Transform3D(Basis(right, up, -forward), Vector3.ZERO)


func _orient_fallback_sun() -> void:
	if fallback_sun_light == null or get_tree().get_first_node_in_group(&"celestial_lights") != null:
		return
	var enu := get_enu_basis()
	var az := deg_to_rad(225.0)
	var el := deg_to_rad(50.0)
	var to_sun: Vector3 = (enu[0] * sin(az) + enu[1] * cos(az)) * cos(el) + enu[2] * sin(el)
	var light_dir := -to_sun.normalized()
	var side := light_dir.cross(enu[2]).normalized()
	fallback_sun_light.global_transform = Transform3D(Basis(side, side.cross(light_dir), -light_dir).orthonormalized(), Vector3.ZERO)


func _update_tilesets() -> void:
	if georeference == null:
		return
	var camera_xform := georeference.get_tx_engine_to_ecef() * global_transform
	for tileset in tilesets:
		if tileset != null:
			tileset.update_tileset(camera_xform)
