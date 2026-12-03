class_name Atmosphere
extends Node
## Physically based atmosphere (Hillaire 2020) for a georeferenced world.
##
## - Computes the transmittance and multiple-scattering LUTs once, and a sky-view LUT for
##   the sun and one for the moon every frame (compute shaders on the main RenderingDevice:
##   Forward+ or Mobile renderer).
## - Puts a sky shader (atmosphere_sky.gdshader) on the WorldEnvironment: sun- and moonlit
##   sky, sun disk, moon with its phase, and stars from the Yale Bright Star Catalogue.
## - Adds aerial perspective (AerialPerspectiveEffect) on the WorldEnvironment's compositor.
## - Exposure: everything is in real units (lux, cd/m2) multiplied by a pre-exposure derived
##   from the illuminance at the camera, so day, twilight and night all land in the display
##   range (and in the 16-bit colour buffer) while nights still read darker than days.
## - Provides the light colours and intensities for CelestialLights.
## - Weather: rain, hail or snow particles around the cameras (a Precipitation child).
##
## Requires the CesiumGeoreference to use the local East-Up-South frame with the camera
## at the origin (GeoFlyCamera does this), so that "up" at the camera is +Y.

const LutShaders := preload("atmosphere_lut_shaders.gd")
const SKY_SHADER := preload("atmosphere_sky.gdshader")
const STAR_CATALOG := "res://addons/cesium_godot/atmosphere/data/bsc5_stars.json"
const STAR_MAP_SIZE := Vector2i(4096, 2048)
## Illuminance of a magnitude-0 star outside the atmosphere (lux).
const V0_STAR_LUX := 2.54e-6
## Illuminance used as the exposure reference ("noon").
const REFERENCE_LUX := 100000.0
## Clear-sky horizontal illuminance during twilight: [sun elevation deg, log10(lux)].
const TWILIGHT_LOG_LUX := [[-18.0, -3.3], [-15.0, -3.0], [-12.0, -2.1], [-10.0, -1.4], [-8.0, -0.6],
		[-6.0, 0.53], [-4.0, 1.3], [-2.0, 2.2], [0.0, 2.9]]

@export var parameters: AtmosphereParameters
@export var celestial_lights: CelestialLights
@export var world_environment: WorldEnvironment

@export_group("Light levels")
## Solar illuminance outside the atmosphere (lux).
@export var sun_illuminance_lux := 120000.0
## Illuminance of the full moon outside the atmosphere (lux).
@export var full_moon_illuminance_lux := 0.3
## Starlight and airglow on a moonless night (lux), used for the exposure.
@export var night_sky_illuminance_lux := 0.0005
## Airglow + unresolved starlight luminance of the moonless sky (cd/m2; ~2e-4 at a dark
## site, about 21.8 mag/arcsec2). Also lights the ground through the sky's ambient light.
## Raise it for a more readable (less physical) night.
@export var airglow_luminance := 0.0002

@export_group("Exposure")
## Display value of a white surface under the reference (noon) illuminance.
@export var exposure_key := 0.85
## How much the exposure compensates for darkness: 0 = fixed exposure (nights are black),
## 1 = full compensation (nights look like days). Eyes and cameras are in between.
@export_range(0.0, 1.0) var adaptation := 0.65
## Lowest display value of a white surface (night floor, like a night-adapted eye or a long
## exposure). 0 = purely physical nights (black ground without moon).
@export_range(0.0, 0.5) var min_brightness := 0.03
## Speed of the eye adaptation (1/s). 0 = instant.
@export var adaptation_speed := 1.5
## If > 0, a fixed exposure in display units per lux (disables the automatic exposure).
@export var exposure_override := 0.0

@export_group("Display")
## Scale of the (very bright) sun disk before tonemapping (1 = physical).
@export var sun_disk_scale := 0.02
## Star brightness multiplier (1 = physical).
@export var star_brightness := 1.0
## Visual boost for the moon disk (1 = physical).
@export var moon_scale := 1.0
## Radiance cubemap size for ambient light and reflections.
@export var radiance_size := Sky.RADIANCE_SIZE_256
## Height (km above the ellipsoid) at which sunlight and moonlight are evaluated for the
## light colours and the exposure: the terrain being lit, not the camera. The camera height
## is used when it is lower. Matters for high or space views (red terminator light).
@export var lit_surface_max_height_km := 2.0

@export_group("Aerial perspective")
## Haze between the camera and the terrain (0 = off, 1 = physical).
@export_range(0.0, 1.0) var aerial_perspective_strength := 1.0
## Maximum ray-march steps per pixel.
@export_range(4, 64) var aerial_perspective_max_steps := 16

@export_group("Weather")
## Precipitation shown around the cameras (particles only: the ground is not affected).
@export var precipitation := Precipitation.Type.NONE
## 0 = none, 1 = heavy.
@export_range(0.0, 1.0) var precipitation_intensity := 0.7
## Wind speed (m/s) carrying the precipitation.
@export_range(0.0, 60.0) var wind_speed := 0.0
## Direction the wind blows from (degrees clockwise from north, as in weather reports).
@export_range(0.0, 360.0) var wind_direction := 0.0
## Multiplies the precipitation particle counts (density / performance).
@export_range(0.1, 2.0) var precipitation_particle_scale := 1.0

var bottom_radius_km := 6360.0
var camera_radius_km := 6361.0
## Current pre-exposure: display units per lux.
var exposure := 1.0 / 120000.0
## Estimated horizontal illuminance at the camera (lux), drives the exposure.
var scene_illuminance_lux := 100000.0
## Moon illuminance outside the atmosphere relative to the sun's (phase included).
var moon_illuminance_ratio := 0.0

var _active := false
var _rd: RenderingDevice
var _sky_material: ShaderMaterial
var _sun_params := RID()
var _moon_params := RID()
var _sampler := RID()
var _textures := {}         # name -> RID
var _texture_wrappers := {} # name -> Texture2DRD
var _pipelines := {}        # name -> [shader RID, pipeline RID]
var _luts_dirty := true
var _aerial_perspective: AerialPerspectiveEffect
var _last_sun_key := Vector2.INF
var _last_moon_key := Vector2.INF
var _exposure_initialised := false
## Horizontal irradiance of the sky from the sky-view LUTs (relative to the light's
## illuminance), measured by an asynchronous readback; < 0 until the first result arrives.
var _sky_irradiance_sun := -1.0
var _sky_irradiance_moon := -1.0
var _readback_pending := {}
## Ground-level luminance transmittance towards the light, indexed by the light's zenith
## cosine (-0.3..1); rebuilt with the LUTs. Used for the exposure seen from high up.
var _ground_t_table := PackedFloat32Array()
const _GROUND_T_SIZE := 64
const _GROUND_T_MIN_MU := -0.3
var _star_flux_scale := 1.0
var _precipitation: Precipitation


func _ready() -> void:
	add_to_group(&"atmosphere")
	process_priority = 110 # after CelestialLights (100)
	if parameters == null:
		parameters = AtmosphereParameters.new()
	if celestial_lights == null:
		celestial_lights = get_tree().get_first_node_in_group(&"celestial_lights") as CelestialLights
	_precipitation = Precipitation.new()
	_precipitation.name = "Precipitation"
	if celestial_lights != null:
		_precipitation.georeference = celestial_lights.georeference
	add_child(_precipitation)
	_update_weather()
	_rd = RenderingServer.get_rendering_device()
	if _rd == null:
		# Headless runs and the Compatibility renderer have no RenderingDevice
		print_verbose("Atmosphere: no RenderingDevice (headless or Compatibility renderer), sky disabled")
		return
	_setup_sky_material()
	RenderingServer.call_on_render_thread(_create_gpu_resources)
	_sky_material.set_shader_parameter(&"star_map", _build_star_map())
	_active = true


func is_active() -> bool:
	return _active


func _exit_tree() -> void:
	if _rd != null and _active:
		_active = false
		RenderingServer.call_on_render_thread(_free_gpu_resources)


## Transmittance (0..1 per channel) from the camera to space along an engine-space direction.
func transmittance_towards(direction: Vector3) -> Vector3:
	return parameters.transmittance(camera_radius_km, direction.normalized().y, bottom_radius_km)


## Transmittance of the light reaching the lit terrain (below the camera, at most
## lit_surface_max_height_km up), for light colours and the exposure.
func light_transmittance(direction: Vector3) -> Vector3:
	var r := minf(camera_radius_km, bottom_radius_km + lit_surface_max_height_km)
	return parameters.transmittance(r, direction.normalized().y, bottom_radius_km)


## Radius used for the LUTs: the sky-view LUT is only valid inside the atmosphere.
func lut_camera_radius_km() -> float:
	return minf(camera_radius_km, bottom_radius_km + parameters.thickness_km - 0.01)


## RenderingDevice resources shared with other effects (VolumetricClouds): the parameter
## buffer of the sun's sky view (binding 0 layout of atmosphere_lut_shaders.gd), the LUTs and
## their sampler. Empty until they are created on the render thread.
func get_gpu_resources() -> Dictionary:
	if not _active or not _sampler.is_valid() or not _textures.has(&"sky_view_moon"):
		return {}
	return {
		&"params": _sun_params,
		&"sampler": _sampler,
		&"transmittance": _textures[&"transmittance"],
		&"multiscattering": _textures[&"multiscattering"],
		&"sky_view": _textures[&"sky_view"],
		&"sky_view_moon": _textures[&"sky_view_moon"],
	}


## The aerial perspective effect on the compositor (null without a RenderingDevice).
func get_aerial_perspective_effect() -> AerialPerspectiveEffect:
	return _aerial_perspective


## Light energy (display units) for an illuminance in lux, with the current exposure.
func display_illuminance(lux: float) -> float:
	return lux * exposure


## Sky luminance multiplier: LUT radiance is per unit of solar illuminance; Godot's lights
## and the colour buffer use "white Lambertian surface = illuminance", hence the pi.
func get_luminance_scale() -> float:
	return PI * sun_illuminance_lux * exposure


## The Precipitation node driven by the Weather settings.
func get_precipitation() -> Precipitation:
	return _precipitation


func _update_weather() -> void:
	if _precipitation == null:
		return
	_precipitation.type = precipitation
	_precipitation.intensity = precipitation_intensity
	_precipitation.wind_speed = wind_speed
	_precipitation.wind_from_deg = wind_direction
	_precipitation.particle_scale = precipitation_particle_scale


func _process(delta: float) -> void:
	_update_weather()
	if not _active or celestial_lights == null:
		return
	var lat := celestial_lights.observer_latitude
	var height_km := celestial_lights.observer_height / 1000.0
	var bottom := parameters.bottom_radius_km if parameters.bottom_radius_km > 0.0 else _wgs84_geocentric_radius_km(lat)
	if absf(bottom - bottom_radius_km) > 0.5:
		bottom_radius_km = bottom
		_luts_dirty = true
		_ground_t_table.clear()
	camera_radius_km = bottom_radius_km + maxf(height_km, 0.002)

	var sun := celestial_lights.sun_direction
	var moon := celestial_lights.moon_direction
	var phase_angle: float = celestial_lights.moon_phase.get("phase_angle_deg", 180.0)
	moon_illuminance_ratio = full_moon_illuminance_lux * Astronomy.moon_relative_brightness(phase_angle) / sun_illuminance_lux
	_update_exposure(delta)

	# Sky-view LUTs: only when the camera height or the light's zenith angle changed
	var sun_key := Vector2(lut_camera_radius_km(), sun.y)
	var moon_key := Vector2(lut_camera_radius_km(), moon.y)
	var do_sun := _luts_dirty or sun_key.distance_to(_last_sun_key) > 1e-5
	var do_moon := _luts_dirty or moon_key.distance_to(_last_moon_key) > 1e-5
	if do_sun or do_moon:
		_last_sun_key = sun_key
		_last_moon_key = moon_key
		RenderingServer.call_on_render_thread(_dispatch.bind(
				_pack_parameters(sun.y), _pack_parameters(moon.y), _luts_dirty, do_sun, do_moon))
		_luts_dirty = false

	var luminance_scale := get_luminance_scale()
	var m := _sky_material
	m.set_shader_parameter(&"bottom_radius", bottom_radius_km)
	m.set_shader_parameter(&"top_radius", bottom_radius_km + parameters.thickness_km)
	m.set_shader_parameter(&"camera_radius", camera_radius_km)
	m.set_shader_parameter(&"sun_direction", sun)
	m.set_shader_parameter(&"sun_color", parameters.sun_color)
	m.set_shader_parameter(&"luminance_scale", luminance_scale)
	m.set_shader_parameter(&"sun_disk_scale", sun_disk_scale)
	m.set_shader_parameter(&"moon_direction", moon)
	m.set_shader_parameter(&"moon_illuminance_ratio", moon_illuminance_ratio)
	m.set_shader_parameter(&"airglow", airglow_luminance / sun_illuminance_lux)
	_set_medium_parameters(m)
	m.set_shader_parameter(&"moon_angular_radius", celestial_lights.moon_angular_radius)
	m.set_shader_parameter(&"moon_scale", moon_scale)
	m.set_shader_parameter(&"engine_to_stars", celestial_lights.j2000_to_engine.transposed())
	# Star map texel (at the equator) -> luminance relative to the sun's illuminance
	var texel_solid_angle := (TAU / STAR_MAP_SIZE.x) * (PI / STAR_MAP_SIZE.y)
	m.set_shader_parameter(&"star_intensity",
			star_brightness * _star_flux_scale * V0_STAR_LUX / texel_solid_angle / sun_illuminance_lux)

	if _aerial_perspective != null:
		_aerial_perspective.sun_direction = sun
		_aerial_perspective.moon_direction = moon
		_aerial_perspective.moon_illuminance_ratio = moon_illuminance_ratio
		_aerial_perspective.luminance_scale = luminance_scale
		_aerial_perspective.strength = aerial_perspective_strength
		_aerial_perspective.max_steps = aerial_perspective_max_steps
		_aerial_perspective.camera_radius_km = camera_radius_km


func _set_medium_parameters(m: ShaderMaterial) -> void:
	var p := parameters
	m.set_shader_parameter(&"rayleigh_scattering", p.rayleigh_scattering)
	m.set_shader_parameter(&"rayleigh_exp", -1.0 / p.rayleigh_scale_height_km)
	m.set_shader_parameter(&"mie_scattering", p.mie_scattering)
	m.set_shader_parameter(&"mie_absorption", p.mie_absorption)
	m.set_shader_parameter(&"mie_g", p.mie_anisotropy)
	m.set_shader_parameter(&"mie_exp", -1.0 / p.mie_scale_height_km)
	m.set_shader_parameter(&"ozone_absorption", p.ozone_absorption)
	m.set_shader_parameter(&"ozone_center", p.ozone_center_km)
	m.set_shader_parameter(&"ozone_half_width", p.ozone_half_width_km)
	m.set_shader_parameter(&"ground_albedo", p.ground_albedo)


# ---------------------------------------------------------------- exposure

## Illuminance (lux) that drives the exposure. Near the ground: the horizontal illuminance
## at the camera (local_illuminance). High up the planet fills the view instead, so it blends
## (20 -> 100 km) to the average illuminance of the visible planet cap.
func estimate_scene_illuminance() -> float:
	var local := local_illuminance()
	var height_km := camera_radius_km - bottom_radius_km
	var w := smoothstep(20.0, 100.0, height_km)
	if w <= 0.0:
		return local
	var cap := visible_cap_illuminance()
	return exp(lerpf(log(maxf(local, 1e-9)), log(maxf(cap, 1e-9)), w))


## Average ground illuminance over the part of the planet visible from the camera
## (sun + moon, direct + a clear-sky diffuse estimate), plus the night floor.
func visible_cap_illuminance() -> float:
	if _ground_t_table.is_empty():
		_build_ground_t_table()
	var r := camera_radius_km
	var cos_alpha := clampf(bottom_radius_km / r, 0.0, 1.0) # cap half-angle seen from the centre
	var sun := celestial_lights.sun_direction
	var moon := celestial_lights.moon_direction
	var moon_lux := sun_illuminance_lux * moon_illuminance_ratio
	const RINGS := 8
	const SECTORS := 12
	var total := 0.0
	for i in RINGS:
		# Uniform in area: cos(theta) uniform between cos_alpha and 1
		var cos_t := lerpf(1.0, cos_alpha, (i + 0.5) / RINGS)
		var sin_t := sqrt(maxf(0.0, 1.0 - cos_t * cos_t))
		for j in SECTORS:
			var phi := TAU * (j + 0.5) / SECTORS
			var n := Vector3(sin_t * cos(phi), cos_t, sin_t * sin(phi)) # engine space, +Y = up at the camera
			total += sun_illuminance_lux * _ground_light(n.dot(sun)) + moon_lux * _ground_light(n.dot(moon))
	return night_sky_illuminance_lux + total / (RINGS * SECTORS)


## Ground illuminance per unit of light illuminance for a light at zenith cosine mu:
## direct (transmittance * mu) + a clear-sky diffuse term that fades through twilight.
func _ground_light(mu: float) -> float:
	var direct := 0.0
	if mu > 0.0:
		var x := clampf((mu - _GROUND_T_MIN_MU) / (1.0 - _GROUND_T_MIN_MU), 0.0, 1.0) * (_GROUND_T_SIZE - 1)
		var i := mini(int(x), _GROUND_T_SIZE - 2)
		direct = lerpf(_ground_t_table[i], _ground_t_table[i + 1], x - i) * mu
	var diffuse := 0.13 * smoothstep(-0.1, 0.35, mu) * sqrt(clampf(mu + 0.1, 0.0, 1.0))
	return direct + diffuse


func _build_ground_t_table() -> void:
	_ground_t_table.resize(_GROUND_T_SIZE)
	var r := bottom_radius_km + 0.01
	for i in _GROUND_T_SIZE:
		var mu := lerpf(_GROUND_T_MIN_MU, 1.0, float(i) / (_GROUND_T_SIZE - 1))
		var t := parameters.transmittance(r, mu, bottom_radius_km, 24)
		_ground_t_table[i] = 0.2126 * t.x + 0.7152 * t.y + 0.0722 * t.z


## Horizontal illuminance (lux) at the camera from sun + sky, moon and the night sky.
## The sky part is measured from the rendered sky (sky-view LUTs), so the exposure matches
## what is on screen; before the first measurement a clear-sky table is used.
func local_illuminance() -> float:
	var sun_el: float = celestial_lights.sun_azimuth_elevation.y
	var lux := night_sky_illuminance_lux
	if _sky_irradiance_sun >= 0.0:
		lux += sun_illuminance_lux * _sky_irradiance_sun
		if sun_el > 0.0:
			var ts := light_transmittance(celestial_lights.sun_direction)
			lux += sun_illuminance_lux * (0.2126 * ts.x + 0.7152 * ts.y + 0.0722 * ts.z) * sin(deg_to_rad(sun_el))
		var moon_el_m: float = celestial_lights.moon_azimuth_elevation.y
		var moon_lux := sun_illuminance_lux * moon_illuminance_ratio
		lux += moon_lux * maxf(_sky_irradiance_moon, 0.0)
		if moon_el_m > 0.0:
			var tm := light_transmittance(celestial_lights.moon_direction)
			lux += moon_lux * (0.2126 * tm.x + 0.7152 * tm.y + 0.0722 * tm.z) * sin(deg_to_rad(moon_el_m))
		return lux
	if sun_el >= 0.0:
		var t := light_transmittance(celestial_lights.sun_direction)
		var direct := sun_illuminance_lux * (0.2126 * t.x + 0.7152 * t.y + 0.0722 * t.z) * sin(deg_to_rad(sun_el))
		# Clear-sky diffuse illuminance (klux), ~0.8 at sunset to ~16 with the sun overhead
		var diffuse := (0.8 + 15.5 * sqrt(sin(deg_to_rad(sun_el)))) * 1000.0
		lux += direct + diffuse
	else:
		lux += _twilight_lux(sun_el)
	var moon_el: float = celestial_lights.moon_azimuth_elevation.y
	if moon_el > 0.0:
		lux += sun_illuminance_lux * moon_illuminance_ratio * sin(deg_to_rad(moon_el))
	return lux


func _twilight_lux(sun_el: float) -> float:
	if sun_el <= TWILIGHT_LOG_LUX[0][0]:
		return 0.0
	for i in range(1, TWILIGHT_LOG_LUX.size()):
		var a: Array = TWILIGHT_LOG_LUX[i - 1]
		var b: Array = TWILIGHT_LOG_LUX[i]
		if sun_el <= b[0]:
			var f: float = (sun_el - a[0]) / (b[0] - a[0])
			return pow(10.0, lerpf(float(a[1]), float(b[1]), f))
	return pow(10.0, TWILIGHT_LOG_LUX[-1][1])


func _update_exposure(delta: float) -> void:
	scene_illuminance_lux = estimate_scene_illuminance()
	var target: float
	if exposure_override > 0.0:
		target = exposure_override
	else:
		# Partial adaptation: display level falls as (E / E_ref)^(1 - adaptation)
		var relative := maxf(scene_illuminance_lux, 1e-6) / REFERENCE_LUX
		target = exposure_key / (REFERENCE_LUX * pow(relative, adaptation))
		target = maxf(target, min_brightness / maxf(scene_illuminance_lux, 1e-6))
	if not _exposure_initialised or adaptation_speed <= 0.0 or exposure_override > 0.0:
		exposure = target
		_exposure_initialised = true
	else:
		var k := 1.0 - exp(-delta * adaptation_speed)
		exposure = exp(lerpf(log(exposure), log(target), k))


# ---------------------------------------------------------------- setup

func _setup_sky_material() -> void:
	_sky_material = ShaderMaterial.new()
	_sky_material.shader = SKY_SHADER
	if world_environment == null:
		for node in get_tree().root.find_children("*", "WorldEnvironment", true, false):
			world_environment = node
			break
	if world_environment == null:
		push_warning("Atmosphere: no WorldEnvironment found, the sky is not shown")
		return
	if world_environment.environment == null:
		world_environment.environment = Environment.new()
	var env := world_environment.environment
	var sky := Sky.new()
	sky.sky_material = _sky_material
	# Incremental: the radiance (ambient + reflections) follows the sun without a per-frame spike
	sky.process_mode = Sky.PROCESS_MODE_INCREMENTAL
	sky.radiance_size = radiance_size
	env.background_mode = Environment.BG_SKY
	env.background_energy_multiplier = 1.0
	env.sky = sky
	env.ambient_light_source = Environment.AMBIENT_SOURCE_SKY
	env.ambient_light_energy = 1.0
	env.ambient_light_sky_contribution = 1.0
	env.reflected_light_source = Environment.REFLECTION_SOURCE_SKY
	# Godot's fog would double-count the atmosphere
	env.fog_enabled = false
	env.volumetric_fog_enabled = false
	# Aerial perspective as a compositor effect on the environment
	_aerial_perspective = AerialPerspectiveEffect.new()
	var compositor := world_environment.compositor
	if compositor == null:
		compositor = Compositor.new()
		world_environment.compositor = compositor
	var effects := compositor.compositor_effects
	effects.append(_aerial_perspective)
	compositor.compositor_effects = effects


func _pack_parameters(light_zenith_cos: float) -> PackedByteArray:
	var p := parameters
	var values := PackedFloat32Array([
		bottom_radius_km, bottom_radius_km + p.thickness_km, lut_camera_radius_km(), 0.0,
		p.rayleigh_scattering.x, p.rayleigh_scattering.y, p.rayleigh_scattering.z, -1.0 / p.rayleigh_scale_height_km,
		p.mie_scattering, p.mie_absorption, p.mie_anisotropy, -1.0 / p.mie_scale_height_km,
		p.ozone_absorption.x, p.ozone_absorption.y, p.ozone_absorption.z, p.ozone_center_km,
		p.ozone_half_width_km, light_zenith_cos, 0.0, 0.0,
		p.ground_albedo.x, p.ground_albedo.y, p.ground_albedo.z, 0.0,
		p.sun_color.x, p.sun_color.y, p.sun_color.z, 0.0,
	])
	return values.to_byte_array()


# ---------------------------------------------------------------- render thread

func _create_gpu_resources() -> void:
	_sun_params = _rd.storage_buffer_create(28 * 4, _pack_parameters(1.0))
	_moon_params = _rd.storage_buffer_create(28 * 4, _pack_parameters(-1.0))
	var sampler_state := RDSamplerState.new()
	sampler_state.mag_filter = RenderingDevice.SAMPLER_FILTER_LINEAR
	sampler_state.min_filter = RenderingDevice.SAMPLER_FILTER_LINEAR
	sampler_state.repeat_u = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE
	sampler_state.repeat_v = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE
	_sampler = _rd.sampler_create(sampler_state)

	_create_texture(&"transmittance", LutShaders.TRANSMITTANCE_SIZE)
	_create_texture(&"multiscattering", LutShaders.MULTISCATTERING_SIZE)
	_create_texture(&"sky_view", LutShaders.SKY_VIEW_SIZE, true, true)
	_create_texture(&"sky_view_moon", LutShaders.SKY_VIEW_SIZE, true, true)
	_create_pipeline(&"transmittance", LutShaders.TRANSMITTANCE)
	_create_pipeline(&"multiscattering", LutShaders.MULTISCATTERING)
	_create_pipeline(&"sky_view", LutShaders.SKY_VIEW)
	_sky_material.set_shader_parameter(&"transmittance_lut", _texture_wrappers[&"transmittance"])
	_sky_material.set_shader_parameter(&"sky_view_lut", _texture_wrappers[&"sky_view"])
	_sky_material.set_shader_parameter(&"sky_view_moon_lut", _texture_wrappers[&"sky_view_moon"])
	_sky_material.set_shader_parameter(&"multiscattering_lut", _texture_wrappers[&"multiscattering"])
	if _aerial_perspective != null:
		_aerial_perspective.params_buffer = _sun_params
		_aerial_perspective.transmittance_lut = _textures[&"transmittance"]
		_aerial_perspective.multiscattering_lut = _textures[&"multiscattering"]
		_aerial_perspective.lut_sampler = _sampler


func _create_texture(lut_name: StringName, size: Vector2i, full_float := false, readable := false) -> void:
	var format := RDTextureFormat.new()
	format.width = size.x
	format.height = size.y
	# Sky-view radiances are relative to the light's illuminance and go down to ~1e-9 in deep
	# twilight: fp16 (subnormal below 6e-5) shows contour bands there, so those use fp32.
	format.format = RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT if full_float else RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT
	format.usage_bits = RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT | RenderingDevice.TEXTURE_USAGE_STORAGE_BIT
	if readable:
		format.usage_bits |= RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
	var texture := _rd.texture_create(format, RDTextureView.new())
	_textures[lut_name] = texture
	var wrapper := Texture2DRD.new()
	wrapper.texture_rd_rid = texture
	_texture_wrappers[lut_name] = wrapper


func _create_pipeline(shader_name: StringName, source: String) -> void:
	var shader_source := RDShaderSource.new()
	shader_source.language = RenderingDevice.SHADER_LANGUAGE_GLSL
	shader_source.source_compute = source
	var spirv := _rd.shader_compile_spirv_from_source(shader_source)
	if spirv.compile_error_compute != "":
		push_error("Atmosphere: %s shader failed to compile:\n%s" % [shader_name, spirv.compile_error_compute])
		return
	var shader := _rd.shader_create_from_spirv(spirv, "atmosphere_" + shader_name)
	_pipelines[shader_name] = [shader, _rd.compute_pipeline_create(shader)]


func _dispatch(sun_params: PackedByteArray, moon_params: PackedByteArray, all_luts: bool, do_sun: bool, do_moon: bool) -> void:
	if not _sun_params.is_valid():
		return
	_rd.buffer_update(_sun_params, 0, sun_params.size(), sun_params)
	_rd.buffer_update(_moon_params, 0, moon_params.size(), moon_params)
	if all_luts:
		_run(&"transmittance", &"transmittance", _sun_params, LutShaders.TRANSMITTANCE_SIZE, [])
		_run(&"multiscattering", &"multiscattering", _sun_params, LutShaders.MULTISCATTERING_SIZE, [&"transmittance"])
	if do_sun:
		_run(&"sky_view", &"sky_view", _sun_params, LutShaders.SKY_VIEW_SIZE, [&"transmittance", &"multiscattering"])
		_request_irradiance(&"sky_view")
	if do_moon:
		_run(&"sky_view", &"sky_view_moon", _moon_params, LutShaders.SKY_VIEW_SIZE, [&"transmittance", &"multiscattering"])
		_request_irradiance(&"sky_view_moon")


## Asynchronous readback of a sky-view LUT (no GPU stall); at most one in flight per LUT.
func _request_irradiance(lut_name: StringName) -> void:
	if _readback_pending.get(lut_name, false):
		return
	_readback_pending[lut_name] = true
	var radii := Vector2(lut_camera_radius_km(), bottom_radius_km)
	_rd.texture_get_data_async(_textures[lut_name], 0, _on_sky_view_data.bind(lut_name, radii))


func _on_sky_view_data(data: PackedByteArray, lut_name: StringName, radii: Vector2) -> void:
	_readback_pending[lut_name] = false
	var e := _sky_view_irradiance(data, radii.x, radii.y)
	if lut_name == &"sky_view":
		_sky_irradiance_sun = e
	else:
		_sky_irradiance_moon = e


## Horizontal irradiance (luminance-weighted) of the upper hemisphere of a sky-view LUT
## (rgba32f), inverting the LUT's non-linear mapping. Every 3rd texel: ~2300 samples.
static func _sky_view_irradiance(data: PackedByteArray, r: float, rb: float) -> float:
	var size := LutShaders.SKY_VIEW_SIZE
	if data.size() < size.x * size.y * 16:
		return -1.0
	var beta := acos(clampf(sqrt(maxf(r * r - rb * rb, 0.0)) / r, -1.0, 1.0))
	var zenith_horizon := PI - beta
	const STEP := 3
	var du := float(STEP) / size.x * (size.x + 1.0) / size.x
	var dv := float(STEP) / size.y * (size.y + 1.0) / size.y
	var total := 0.0
	for y in range(1, size.y / 2, STEP):
		# Texel centre -> unit v (undo from_unit_to_sub_uvs); sky half is v in [0, 0.5)
		var v := ((y + 0.5) / size.y) * (size.y + 1.0) / size.y - 0.5 / size.y
		var cs := clampf(2.0 * v, 0.0, 1.0)
		var theta := zenith_horizon * (1.0 - (1.0 - cs) * (1.0 - cs))
		var cos_t := cos(theta)
		if cos_t <= 0.0:
			continue
		var d_theta := zenith_horizon * 2.0 * (1.0 - cs) * 2.0 * dv
		var row := 0.0
		for x in range(1, size.x, STEP):
			var u := clampf(((x + 0.5) / size.x) * (size.x + 1.0) / size.x - 0.5 / size.x, 0.0, 0.999)
			var d_phi := 2.0 / sqrt(1.0 - u * u) * du
			var o := (y * size.x + x) * 16
			var lum := 0.2126 * data.decode_float(o) + 0.7152 * data.decode_float(o + 4) + 0.0722 * data.decode_float(o + 8)
			row += lum * d_phi
		total += row * cos_t * sin(theta) * d_theta
	# The LUT covers azimuths 0..pi (symmetric about the light's vertical plane)
	return 2.0 * total


func _run(shader_name: StringName, output: StringName, params: RID, size: Vector2i, inputs: Array) -> void:
	if not _pipelines.has(shader_name):
		return
	var shader: RID = _pipelines[shader_name][0]
	var uniforms: Array[RDUniform] = []
	var u_params := RDUniform.new()
	u_params.uniform_type = RenderingDevice.UNIFORM_TYPE_STORAGE_BUFFER
	u_params.binding = 0
	u_params.add_id(params)
	uniforms.append(u_params)
	var u_out := RDUniform.new()
	u_out.uniform_type = RenderingDevice.UNIFORM_TYPE_IMAGE
	u_out.binding = 1
	u_out.add_id(_textures[output])
	uniforms.append(u_out)
	for i in inputs.size():
		var u_in := RDUniform.new()
		u_in.uniform_type = RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE
		u_in.binding = 2 + i
		u_in.add_id(_sampler)
		u_in.add_id(_textures[inputs[i]])
		uniforms.append(u_in)
	# UniformSetCacheRD reuses identical sets across frames
	var uniform_set := UniformSetCacheRD.get_cache(shader, 0, uniforms)
	var list := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(list, _pipelines[shader_name][1])
	_rd.compute_list_bind_uniform_set(list, uniform_set, 0)
	_rd.compute_list_dispatch(list, ceili(size.x / 8.0), ceili(size.y / 8.0), 1)
	_rd.compute_list_end()


func _free_gpu_resources() -> void:
	if _aerial_perspective != null:
		_aerial_perspective.params_buffer = RID()
		_aerial_perspective.transmittance_lut = RID()
		_aerial_perspective.multiscattering_lut = RID()
	for shader_name in _pipelines:
		_rd.free_rid(_pipelines[shader_name][1])
		_rd.free_rid(_pipelines[shader_name][0])
	_pipelines.clear()
	for lut_name in _texture_wrappers:
		(_texture_wrappers[lut_name] as Texture2DRD).texture_rd_rid = RID()
	for lut_name in _textures:
		_rd.free_rid(_textures[lut_name])
	_textures.clear()
	for rid in [_sampler, _sun_params, _moon_params]:
		if rid.is_valid():
			_rd.free_rid(rid)


# ---------------------------------------------------------------- stars

## Equirectangular J2000 star map (u = right ascension, v = 90 deg - declination).
## Each star is splatted bilinearly; rgb = colour, a = (flux / brightest texel)^(1/4).
func _build_star_map() -> ImageTexture:
	var file := FileAccess.open(STAR_CATALOG, FileAccess.READ)
	if file == null:
		push_warning("Atmosphere: star catalogue not found: " + STAR_CATALOG)
		return null
	var data: Variant = JSON.parse_string(file.get_as_text())
	if not data is Dictionary:
		push_warning("Atmosphere: cannot parse the star catalogue")
		return null
	var w := STAR_MAP_SIZE.x
	var h := STAR_MAP_SIZE.y
	# Only ~4 texels per star are touched: accumulate sparsely (texel index -> linear rgb flux)
	var texels := {}
	for star in data.stars:
		var f := pow(10.0, -0.4 * float(star[2])) # relative flux, V = 0 -> 1
		var colour := Vector3(float(star[3]), float(star[4]), float(star[5])) * f
		var x := float(star[0]) / 360.0 * w - 0.5
		var y := (90.0 - float(star[1])) / 180.0 * h - 0.5
		var x0 := floori(x)
		var y0 := floori(y)
		var fx := x - x0
		var fy := y - y0
		for j in 2:
			var py := clampi(y0 + j, 0, h - 1)
			var wy := fy if j == 1 else 1.0 - fy
			for i in 2:
				var idx := py * w + posmod(x0 + i, w)
				var wx := fx if i == 1 else 1.0 - fx
				texels[idx] = texels.get(idx, Vector3.ZERO) + colour * (wx * wy)
	var max_flux := 0.0
	for c: Vector3 in texels.values():
		max_flux = maxf(max_flux, maxf(c.x, maxf(c.y, c.z)))
	var bytes := PackedByteArray()
	bytes.resize(w * h * 4) # zero-filled
	for idx: int in texels:
		var c: Vector3 = texels[idx]
		var peak := maxf(c.x, maxf(c.y, c.z))
		if peak <= 0.0:
			continue
		var o := idx * 4
		bytes[o] = int(c.x / peak * 255.0)
		bytes[o + 1] = int(c.y / peak * 255.0)
		bytes[o + 2] = int(c.z / peak * 255.0)
		bytes[o + 3] = clampi(int(round(pow(peak / max_flux, 0.25) * 255.0)), 0, 255)
	# Decoded a^4 is relative to the brightest texel; this converts back to "V = 0 star = 1"
	_star_flux_scale = max_flux
	var image := Image.create_from_data(w, h, false, Image.FORMAT_RGBA8, bytes)
	return ImageTexture.create_from_image(image)


static func _wgs84_geocentric_radius_km(lat_deg: float) -> float:
	const A := 6378.137
	const B := 6356.7523
	var lat := deg_to_rad(lat_deg)
	var c := cos(lat)
	var s := sin(lat)
	return sqrt((pow(A * A * c, 2.0) + pow(B * B * s, 2.0)) / (pow(A * c, 2.0) + pow(B * s, 2.0)))
