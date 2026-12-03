@tool
class_name AtmosphereParameters
extends Resource
## Physical description of a planet's atmosphere (Hillaire 2020 model).
## Distances are in kilometres, coefficients per kilometre. Defaults: Earth.

## Planet radius (km). 0 = use the WGS84 geocentric radius under the camera.
@export var bottom_radius_km := 0.0
## Thickness of the atmosphere (km).
@export var thickness_km := 100.0

@export_group("Rayleigh (air molecules)")
@export var rayleigh_scattering := Vector3(5.802e-3, 13.558e-3, 33.1e-3)
@export var rayleigh_scale_height_km := 8.0

@export_group("Mie (aerosols, haze)")
@export var mie_scattering := 3.996e-3
@export var mie_absorption := 0.444e-3
@export_range(0.0, 0.999) var mie_anisotropy := 0.8
@export var mie_scale_height_km := 1.2

@export_group("Ozone")
@export var ozone_absorption := Vector3(0.650e-3, 1.881e-3, 0.085e-3)
@export var ozone_center_km := 25.0
@export var ozone_half_width_km := 15.0

@export_group("Ground and sun")
## Average albedo of the ground, for light bounced back into the atmosphere.
@export var ground_albedo := Vector3(0.3, 0.3, 0.3)
## Colour of sunlight outside the atmosphere (multiplied by the intensity set on the Atmosphere node).
@export var sun_color := Vector3(1.0, 1.0, 1.0)


## Densities at an altitude (km above the planet surface): x = Rayleigh, y = Mie, z = ozone.
func densities(h_km: float) -> Vector3:
	return Vector3(
		exp(-h_km / rayleigh_scale_height_km),
		exp(-h_km / mie_scale_height_km),
		maxf(0.0, 1.0 - absf(h_km - ozone_center_km) / ozone_half_width_km))


## Extinction coefficient (per km) at an altitude, per colour channel.
func extinction(h_km: float) -> Vector3:
	var d := densities(h_km)
	return rayleigh_scattering * d.x + Vector3.ONE * (mie_scattering + mie_absorption) * d.y + ozone_absorption * d.z


## Transmittance from a point at radius r (km) towards a direction with zenith cosine mu
## to the top of the atmosphere (zero if the ray hits the planet). CPU version, for light colours.
func transmittance(r_km: float, mu: float, bottom_km: float, steps := 40) -> Vector3:
	var top := bottom_km + thickness_km
	# Hits the ground?
	var disc_ground := r_km * r_km * (mu * mu - 1.0) + bottom_km * bottom_km
	if mu < 0.0 and disc_ground >= 0.0:
		return Vector3.ZERO
	var disc := r_km * r_km * (mu * mu - 1.0) + top * top
	if r_km > top:
		# Above the atmosphere: no air unless the ray enters it; then start at the entry point
		if disc < 0.0 or mu >= 0.0:
			return Vector3.ONE
		var t_enter := -r_km * mu - sqrt(disc)
		var r_entry := top
		mu = clampf((r_km * mu + t_enter) / r_entry, -1.0, 1.0)
		r_km = r_entry
		disc = r_km * r_km * (mu * mu - 1.0) + top * top
	var length := maxf(0.0, -r_km * mu + sqrt(maxf(disc, 0.0)))
	var dt := length / steps
	var optical_depth := Vector3.ZERO
	var sin_t := sqrt(maxf(0.0, 1.0 - mu * mu))
	for i in steps:
		var t := (i + 0.5) * dt
		var x := t * sin_t
		var y := r_km + t * mu
		var h := sqrt(x * x + y * y) - bottom_km
		optical_depth += extinction(h) * dt
	return Vector3(exp(-optical_depth.x), exp(-optical_depth.y), exp(-optical_depth.z))
