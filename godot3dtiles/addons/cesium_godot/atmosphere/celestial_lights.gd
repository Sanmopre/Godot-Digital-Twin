class_name CelestialLights
extends Node
## Drives a sun and a moon DirectionalLight3D from a CelestialClock, for an observer
## at the CesiumGeoreference origin (where the floating-origin camera sits).
##
## It runs after the camera (high process_priority): the engine frame is re-oriented
## whenever the origin moves, so world-space directions are recomputed every frame.
##
## With an active Atmosphere, intensities are physical: lux outside the atmosphere times
## the atmosphere's transmittance and its exposure (display units per lux). Without one,
## the relative values of the Intensity group are used with a simple horizon fade.

@export var clock: CelestialClock
@export var georeference: CesiumGeoreference
@export var sun_light: DirectionalLight3D
@export var moon_light: DirectionalLight3D
## Optional. When active, light colours come from the atmosphere's transmittance
## (orange sun at sunset, no light once the sun is below the horizon) instead of a fixed fade.
@export var atmosphere: Atmosphere

@export_group("Intensity")
## Without an atmosphere: sun light_energy with the sun high in the sky.
@export var sun_energy := 1.0
## Without an atmosphere: moon light_energy at full moon, high in the sky.
@export var moon_energy := 0.05
## Below this sun elevation (degrees) the sun light is off.
@export var sun_off_elevation := -2.0

## Outputs, in engine space (unit vectors pointing TO the body), updated every frame.
var sun_direction := Vector3.UP
var moon_direction := Vector3.UP
## Rotation from the celestial (ECI, of date) frame to engine space.
var eci_to_engine := Basis()
## Rotation from J2000 equatorial coordinates (star catalogues) to engine space (includes precession).
var j2000_to_engine := Basis()
## Apparent angular radius of the moon (radians), from its topocentric distance.
var moon_angular_radius := 0.00452
## Topocentric azimuth (deg clockwise from north) / elevation (deg) at the origin.
var sun_azimuth_elevation := Vector2.ZERO
var moon_azimuth_elevation := Vector2.ZERO
var moon_phase := {}
## Observer position at the origin.
var observer_latitude := 0.0
var observer_longitude := 0.0
var observer_height := 0.0


func _ready() -> void:
	process_priority = 100
	add_to_group(&"celestial_lights")
	if clock == null:
		clock = get_tree().get_first_node_in_group(&"celestial_clock") as CelestialClock
	if atmosphere == null:
		atmosphere = get_tree().get_first_node_in_group(&"atmosphere") as Atmosphere
	update_now()


func _process(_delta: float) -> void:
	update_now()


func update_now() -> void:
	if clock == null or georeference == null:
		return
	var jd := clock.get_julian_date()
	observer_latitude = georeference.latitude
	observer_longitude = georeference.longitude
	observer_height = georeference.altitude

	var ecef_to_engine: Basis = georeference.get_ecef_to_engine_basis()
	var eci_to_ecef := Astronomy.eci_to_ecef_basis(jd)
	eci_to_engine = ecef_to_engine * eci_to_ecef
	j2000_to_engine = eci_to_engine * Astronomy.precession_basis(jd)

	# Sun: at infinity, the same direction for every observer
	var sun := Astronomy.sun_position(jd)
	var sun_ecef := _to_vector(Astronomy.eci_to_ecef(sun.eci, jd))
	sun_direction = (ecef_to_engine * sun_ecef).normalized()
	sun_azimuth_elevation = Astronomy.azimuth_elevation(sun_ecef, observer_latitude, observer_longitude)

	# Moon: topocentric (parallax up to ~1 degree). Subtract the observer in double.
	var moon := Astronomy.moon_position(jd)
	var moon_unit_ecef := Astronomy.eci_to_ecef(moon.eci, jd)
	var obs := Astronomy.lla_to_ecef(observer_latitude, observer_longitude, observer_height)
	var dist_m: float = moon.distance_km * 1000.0
	var moon_offset := Vector3(
			moon_unit_ecef[0] * dist_m - obs[0],
			moon_unit_ecef[1] * dist_m - obs[1],
			moon_unit_ecef[2] * dist_m - obs[2])
	var moon_ecef := moon_offset.normalized()
	moon_angular_radius = asin(1737400.0 / moon_offset.length())
	moon_direction = (ecef_to_engine * moon_ecef).normalized()
	moon_azimuth_elevation = Astronomy.azimuth_elevation(moon_ecef, observer_latitude, observer_longitude)
	moon_phase = Astronomy.moon_phase(sun, moon)

	_apply_lights()


func _apply_lights() -> void:
	var sun_el := sun_azimuth_elevation.y
	var use_atmosphere := atmosphere != null and atmosphere.is_active()
	if sun_light != null:
		_aim(sun_light, sun_direction)
		if use_atmosphere:
			# Sunlight reaching the camera: reddened and dimmed by the air, zero below the horizon
			var t := atmosphere.light_transmittance(sun_direction)
			sun_light.light_color = Color(t.x, t.y, t.z)
			sun_light.light_energy = atmosphere.display_illuminance(atmosphere.sun_illuminance_lux)
		else:
			# Fade out between the horizon and sun_off_elevation
			var fade := clampf((sun_el - sun_off_elevation) / (2.0 - sun_off_elevation), 0.0, 1.0)
			sun_light.light_energy = sun_energy * fade
		# Keep it visible: the sky shader reads the sun from its own uniforms, and an
		# always-present LIGHT0 keeps the light order stable
		sun_light.visible = true
	if moon_light != null:
		_aim(moon_light, moon_direction)
		var moon_el := moon_azimuth_elevation.y
		var above := clampf((moon_el + 1.0) / 3.0, 0.0, 1.0)
		var brightness := Astronomy.moon_relative_brightness(moon_phase.get("phase_angle_deg", 180.0))
		if use_atmosphere:
			# Physical: by day the moon adds ~1e-6 of the sunlight, so it simply disappears
			var tm := atmosphere.light_transmittance(moon_direction)
			moon_light.light_color = Color(0.95 * tm.x, 0.97 * tm.y, 1.0 * tm.z)
			moon_light.light_energy = atmosphere.display_illuminance(atmosphere.full_moon_illuminance_lux * brightness) * above
		else:
			# Moonlight only matters once the sun is down
			var night := clampf((-sun_el - 2.0) / 6.0, 0.0, 1.0)
			moon_light.light_energy = moon_energy * brightness * above * night
		# Hidden when negligible next to the sun (saves its shadow pass)
		var sun_energy_now := sun_light.light_energy * maxf(sun_light.light_color.get_luminance(), 0.0) if sun_light != null else 0.0
		moon_light.visible = moon_light.light_energy > 0.0005 and moon_light.light_energy > 0.01 * sun_energy_now


## Points a DirectionalLight3D (which shines along its -Z) away from `to_body`.
static func _aim(light: DirectionalLight3D, to_body: Vector3) -> void:
	var forward := -to_body.normalized()
	var helper := Vector3.UP if absf(forward.dot(Vector3.UP)) < 0.99 else Vector3.FORWARD
	var right := forward.cross(helper).normalized()
	var up := right.cross(forward).normalized()
	light.global_transform = Transform3D(Basis(right, up, -forward), Vector3.ZERO)


static func _to_vector(v: Array[float]) -> Vector3:
	return Vector3(v[0], v[1], v[2])
