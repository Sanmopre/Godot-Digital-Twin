class_name VolumetricClouds
extends Node
## Volumetric cloud layer around the globe, lit by the Atmosphere (sun, moon, sky) and
## hazed like the terrain. Add it next to the Atmosphere node; it puts a
## VolumetricCloudsEffect on the same WorldEnvironment compositor, after the aerial perspective.
##
## The cloud shape and march follow SunshineClouds2 (MIT, see LICENSE_SunshineClouds2.txt);
## the layer is a spherical shell and the noise lives in Earth-fixed space (ECEF), so the
## clouds stay in place while the floating origin moves and drift with the wind in
## simulated time (CelestialClock).

@export var atmosphere: Atmosphere
@export var georeference: CesiumGeoreference
@export var clock: CelestialClock

@export_group("Layer")
## Height above the ellipsoid of the cloud base and top (m).
@export var cloud_floor := 1500.0
@export var cloud_ceiling := 6000.0
## Cloud coverage (SunshineClouds2's scale: ~0.7 scattered, ~0.85 broken, 1 overcast).
@export_range(0.0, 1.0) var coverage := 0.82
## Multiplier of the cloud density.
@export_range(0.0, 4.0) var density := 1.0
## Extinction coefficient of the densest cloud (1/m): ~0.02-0.1 for cumulus.
@export var extinction := 0.04
## Exponent on the density (higher = softer edges, crisper cores).
@export_range(0.25, 3.0) var sharpness := 1.0
## Wind at the clouds (m/s) towards east (x) and north (y), in simulated time.
@export var wind := Vector2(8.0, 2.0)

@export_group("Shape")
## Sizes of the noise tiles (m), after SunshineClouds2's defaults scaled to a 4.5 km layer.
@export var extra_large_scale := 320000.0
@export var large_scale := 60000.0
@export var medium_scale := 12000.0
@export var small_scale := 3500.0
@export_range(0.0, 3.0) var detail_power := 1.075

@export_group("Lighting")
## Forward-scattering of the phase function (silver lining).
@export_range(0.0, 0.95) var anisotropy := 0.6
## Dark edges facing the light ("powder" effect): 0 off, 1 full.
@export_range(0.0, 1.0) var powder := 0.5
## Strength of the sky's ambient light on the clouds.
@export_range(0.0, 4.0) var ambient_strength := 1.0
## Length of the shadow rays towards the sun and moon (m) and their sample count.
@export var shadow_ray_length := 4000.0
@export_range(2, 32) var shadow_steps := 6

@export_group("Quality")
## Cloud buffer resolution: 1 full, 2 half, 4 quarter.
@export_range(1, 4) var resolution_divider := 2
@export var min_step := 120.0
@export var max_step := 400.0
@export var max_steps := 160
## Clouds further than this (m) are not drawn.
@export var max_distance := 150000.0
## Step growth with distance: step *= 1 + distance / step_growth_distance.
@export var step_growth_distance := 20000.0
## Temporal accumulation (0 = off, 0.9 = smooth but slower to react).
@export_range(0.0, 0.95) var accumulation := 0.8

var _effect: VolumetricCloudsEffect
var _noise := {}            # name -> Texture
var _noise_ready := false
var _anchor_ecef := PackedFloat64Array()
var _anchor_east := Vector3.ZERO  # ECEF unit vectors at the anchor
var _anchor_north := Vector3.ZERO
var _start_jd := 0.0


func _ready() -> void:
	process_priority = 120 # after Atmosphere (110): uses its exposure and light directions
	if atmosphere == null:
		atmosphere = get_tree().get_first_node_in_group(&"atmosphere") as Atmosphere
	if clock == null:
		clock = get_tree().get_first_node_in_group(&"celestial_clock") as CelestialClock
	if georeference == null and atmosphere != null and atmosphere.celestial_lights != null:
		georeference = atmosphere.celestial_lights.georeference
	if atmosphere == null or georeference == null:
		push_warning("VolumetricClouds: needs an Atmosphere and a CesiumGeoreference, clouds disabled")
		return
	if RenderingServer.get_rendering_device() == null:
		return
	_build_noise()
	_install_effect.call_deferred()


func _exit_tree() -> void:
	if _effect != null:
		_effect.active = false
		if atmosphere != null and atmosphere.world_environment != null and atmosphere.world_environment.compositor != null:
			var compositor := atmosphere.world_environment.compositor
			var effects := compositor.compositor_effects
			effects.erase(_effect)
			compositor.compositor_effects = effects


## Discards the temporal history (call after a camera jump).
func reset_history() -> void:
	if _effect != null:
		_effect.reset_history = true


func _install_effect() -> void:
	var environment := atmosphere.world_environment
	if environment == null:
		return
	if environment.compositor == null:
		environment.compositor = Compositor.new()
	_effect = VolumetricCloudsEffect.new()
	var effects := environment.compositor.compositor_effects
	# Right after the aerial perspective: the scene behind is hazed, the clouds haze themselves
	var index := effects.find(atmosphere.get_aerial_perspective_effect())
	effects.insert(index + 1 if index >= 0 else effects.size(), _effect)
	environment.compositor.compositor_effects = effects


# --- Noise (regenerated with FastNoiseLite from SunshineClouds2's noise settings) -------

func _build_noise() -> void:
	_noise[&"large"] = _noise_3d(FastNoiseLite.TYPE_CELLULAR, 2, 0.0382, true, 0.487)
	_noise[&"medium"] = _noise_3d(FastNoiseLite.TYPE_CELLULAR, 1, 0.0306, false, 0.2)
	_noise[&"small"] = _noise_3d(FastNoiseLite.TYPE_CELLULAR, 2, 0.0727, false, 0.2)
	var xl_noise := FastNoiseLite.new()
	xl_noise.frequency = 0.0039
	var xl := NoiseTexture2D.new()
	xl.width = 1024
	xl.height = 1024
	xl.seamless = true
	xl.seamless_blend_skirt = 0.3
	xl.normalize = true
	xl.noise = xl_noise
	_noise[&"xl"] = xl
	# Height profile (0 = cloud base, 1 = top): r large-shape weight, g small-noise weight,
	# b coverage-map weight. SunshineClouds2's HeightGradient.tres.
	var gradient := Gradient.new()
	gradient.interpolation_mode = Gradient.GRADIENT_INTERPOLATE_CUBIC
	gradient.offsets = PackedFloat32Array([0.0, 0.0707071, 0.179293, 0.560472, 0.876033, 1.0])
	gradient.colors = PackedColorArray([Color(0, 0.278431, 1, 0), Color(1, 0.847059, 1, 0.478431),
			Color(0.93, 1, 1, 0.917647), Color(0.866667, 1, 0.894118, 1), Color(0.8, 0.898039, 0.560784, 1),
			Color(0, 0.92549, 0.345098, 1)])
	var height := GradientTexture1D.new()
	height.gradient = gradient
	height.use_hdr = true
	_noise[&"height"] = height


func _noise_3d(type: int, noise_seed: int, frequency: float, invert: bool, skirt: float) -> NoiseTexture3D:
	var noise := FastNoiseLite.new()
	noise.noise_type = type
	noise.seed = noise_seed
	noise.frequency = frequency
	var texture := NoiseTexture3D.new()
	texture.width = 128
	texture.height = 128
	texture.depth = 128
	texture.seamless = true
	texture.seamless_blend_skirt = skirt
	texture.invert = invert
	texture.normalize = true
	texture.noise = noise
	return texture


## RenderingDevice RID of a texture, or an invalid RID while it is still being generated.
static func _rd_texture(texture: Texture) -> RID:
	if texture == null or not texture.get_rid().is_valid():
		return RID()
	if texture is NoiseTexture3D and (texture as NoiseTexture3D).get_data().is_empty():
		return RID()
	if texture is NoiseTexture2D and (texture as NoiseTexture2D).get_image() == null:
		return RID()
	return RenderingServer.texture_get_rd_texture(texture.get_rid())


# --- Per frame --------------------------------------------------------------------------

func _process(_delta: float) -> void:
	if _effect == null or not atmosphere.is_active():
		return
	var gpu := atmosphere.get_gpu_resources()
	if gpu.is_empty():
		return
	if not _noise_ready:
		var rids := {}
		for key in _noise:
			var rid := _rd_texture(_noise[key])
			if not rid.is_valid():
				return
			rids[key] = rid
		_effect.noise_large = rids[&"large"]
		_effect.noise_medium = rids[&"medium"]
		_effect.noise_small = rids[&"small"]
		_effect.noise_xl = rids[&"xl"]
		_effect.height_gradient = rids[&"height"]
		_noise_ready = true
	_effect.atmosphere_params = gpu[&"params"]
	_effect.lut_sampler = gpu[&"sampler"]
	_effect.transmittance_lut = gpu[&"transmittance"]
	_effect.multiscattering_lut = gpu[&"multiscattering"]
	_effect.sky_view_lut = gpu[&"sky_view"]
	_effect.sky_view_moon_lut = gpu[&"sky_view_moon"]

	# Georeference origin in ECEF (double precision) and the engine -> ECEF rotation
	var origin := PackedFloat64Array([georeference.get_ecef_x(), georeference.get_ecef_y(), georeference.get_ecef_z()])
	var ecef_to_engine: Basis = georeference.get_ecef_to_engine_basis()
	var engine_to_ecef := ecef_to_engine.transposed()
	if _anchor_ecef.is_empty():
		_set_anchor(origin)
		_start_jd = clock.get_julian_date() if clock != null else 0.0
	var seconds := (clock.get_julian_date() - _start_jd) * 86400.0 if clock != null else Time.get_ticks_msec() * 0.001
	var wind_ecef := _anchor_east * wind.x + _anchor_north * wind.y
	# Noise space position of the engine origin: ECEF minus the wind's travel, wrapped per tile
	var shifted := PackedFloat64Array([
		origin[0] - wind_ecef.x * seconds, origin[1] - wind_ecef.y * seconds, origin[2] - wind_ecef.z * seconds])
	var from_anchor := Vector3(shifted[0] - _anchor_ecef[0], shifted[1] - _anchor_ecef[1], shifted[2] - _anchor_ecef[2])

	var tail := PackedFloat32Array()
	tail.resize(56)
	_put(tail, 0, _wrapped(shifted, large_scale), large_scale)
	_put(tail, 4, _wrapped(shifted, medium_scale), medium_scale)
	_put(tail, 8, _wrapped(shifted, small_scale), small_scale)
	# 2D coverage map in the anchor's tangent plane (distortion negligible over a few 100 km)
	var en := Vector3(fposmod(from_anchor.dot(_anchor_east), extra_large_scale),
			fposmod(from_anchor.dot(_anchor_north), extra_large_scale), extra_large_scale)
	_put(tail, 12, en, coverage)
	_put(tail, 16, ecef_to_engine * _anchor_east, 0.0)
	_put(tail, 20, ecef_to_engine * _anchor_north, 0.0)
	var radius := atmosphere.bottom_radius_km * 1000.0
	_put(tail, 24, Vector3(cloud_floor, maxf(cloud_ceiling, cloud_floor + 10.0), radius), georeference.altitude)
	_put(tail, 28, Vector3(min_step, max_step, float(max_steps)), max_distance)
	_put(tail, 32, Vector3(shadow_ray_length, float(shadow_steps), extinction), sharpness)
	_put(tail, 36, Vector3(density, detail_power, anisotropy), powder)
	var lights := atmosphere.celestial_lights
	_put(tail, 40, lights.sun_direction, 0.0) # w: frame index, set by the effect
	_put(tail, 44, lights.moon_direction, atmosphere.moon_illuminance_ratio)
	_put(tail, 48, Vector3(atmosphere.get_luminance_scale(), 0.0, 1.0 / maxf(step_growth_distance, 1.0)), ambient_strength)
	_effect.parameter_tail = tail
	_effect.engine_to_ecef = engine_to_ecef
	_effect.origin_ecef = origin
	_effect.resolution_divider = resolution_divider
	_effect.accumulation = accumulation
	_effect.active = true


func _set_anchor(origin: PackedFloat64Array) -> void:
	_anchor_ecef = origin
	# The georeference origin is at this latitude / longitude (degrees)
	var lat := deg_to_rad(georeference.latitude)
	var lon := deg_to_rad(georeference.longitude)
	_anchor_east = Vector3(-sin(lon), cos(lon), 0.0)
	_anchor_north = Vector3(-sin(lat) * cos(lon), -sin(lat) * sin(lon), cos(lat))


static func _wrapped(p: PackedFloat64Array, tile: float) -> Vector3:
	return Vector3(fposmod(p[0], tile), fposmod(p[1], tile), fposmod(p[2], tile))


static func _put(out: PackedFloat32Array, at: int, v: Vector3, w: float) -> void:
	out[at] = v.x
	out[at + 1] = v.y
	out[at + 2] = v.z
	out[at + 3] = w
