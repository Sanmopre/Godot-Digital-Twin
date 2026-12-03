class_name Astronomy
extends RefCounted
## Low-precision ephemerides for the sun and the moon, Earth rotation and frames.
##
## All angles are in degrees unless the name says otherwise. All maths is done in
## GDScript floats, which are 64-bit. Accuracy: sun ~0.01 deg, moon ~0.05 deg.
## Both are far below what can be seen on screen.
##
## References: J. Meeus, "Astronomical Algorithms", 2nd ed.
##   ch. 7 (Julian Day), 12 (sidereal time), 22 (obliquity), 25 (sun),
##   47 (moon position), 48 (illuminated fraction).
##
## Frames:
##   ECI  = true equator and equinox of date (Z = Earth's axis, X = vernal equinox).
##   ECEF = Earth-fixed (Z = axis, X = Greenwich meridian). ECEF = Rz(-GMST) * ECI.
##   Precession/nutation of the axis and polar motion are ignored (< 1 arcminute).

const J2000 := 2451545.0
const UNIX_EPOCH_JD := 2440587.5
## TT - UTC in seconds (ΔT ~ 69.2 s in the 2020s). Only matters at the 1e-3 degree level.
const DELTA_T := 69.2
const AU_KM := 149597870.7
const SUN_ANGULAR_RADIUS_DEG := 0.2666


static func julian_date_from_unix(unix_seconds: float) -> float:
	return unix_seconds / 86400.0 + UNIX_EPOCH_JD


static func unix_from_julian_date(jd: float) -> float:
	return (jd - UNIX_EPOCH_JD) * 86400.0


## Julian centuries of Terrestrial Time since J2000, from a UTC Julian date.
static func centuries_tt(jd_utc: float) -> float:
	return (jd_utc + DELTA_T / 86400.0 - J2000) / 36525.0


## Greenwich mean sidereal time in degrees [0, 360) (Meeus 12.4, UT1 ~ UTC).
static func gmst_deg(jd_utc: float) -> float:
	var t := (jd_utc - J2000) / 36525.0
	var theta := 280.46061837 + 360.98564736629 * (jd_utc - J2000) \
			+ 0.000387933 * t * t - t * t * t / 38710000.0
	return fposmod(theta, 360.0)


## Mean obliquity of the ecliptic + main nutation term (Meeus 22.2, 25.8).
static func obliquity_deg(t: float) -> float:
	var eps0 := 23.0 + (26.0 + (21.448 - 46.8150 * t - 0.00059 * t * t + 0.001813 * t * t * t) / 60.0) / 60.0
	var omega := 125.04 - 1934.136 * t
	return eps0 + 0.00256 * cos(deg_to_rad(omega))


## Unit vector from ecliptic longitude/latitude (degrees) to equatorial (ECI) axes.
static func ecliptic_to_eci(lambda_deg: float, beta_deg: float, eps_deg: float) -> Vector3:
	var l := deg_to_rad(lambda_deg)
	var b := deg_to_rad(beta_deg)
	var e := deg_to_rad(eps_deg)
	var x := cos(b) * cos(l)
	var y := cos(b) * sin(l)
	var z := sin(b)
	return Vector3(x, y * cos(e) - z * sin(e), y * sin(e) + z * cos(e))


## Sun: {lambda (apparent ecliptic longitude), distance_km, eci (unit vector)} (Meeus ch. 25).
static func sun_position(jd_utc: float) -> Dictionary:
	var t := centuries_tt(jd_utc)
	var l0 := 280.46646 + 36000.76983 * t + 0.0003032 * t * t
	var m := 357.52911 + 35999.05029 * t - 0.0001537 * t * t
	var e := 0.016708634 - 0.000042037 * t - 0.0000001267 * t * t
	var mr := deg_to_rad(m)
	var c := (1.914602 - 0.004817 * t - 0.000014 * t * t) * sin(mr) \
			+ (0.019993 - 0.000101 * t) * sin(2.0 * mr) + 0.000289 * sin(3.0 * mr)
	var true_long := l0 + c
	var nu := deg_to_rad(m + c)
	var r_au := 1.000001018 * (1.0 - e * e) / (1.0 + e * cos(nu))
	var omega := 125.04 - 1934.136 * t
	var lambda := fposmod(true_long - 0.00569 - 0.00478 * sin(deg_to_rad(omega)), 360.0)
	return {
		"lambda": lambda,
		"distance_km": r_au * AU_KM,
		"eci": ecliptic_to_eci(lambda, 0.0, obliquity_deg(t)),
	}


# Periodic terms of Meeus table 47.A / 47.B, truncated to the largest ones.
# Each row: [D, M, M', F, sum_l (1e-6 deg), sum_r (1e-3 km)]
const _MOON_LR := [
	[0, 0, 1, 0, 6288774, -20905355],
	[2, 0, -1, 0, 1274027, -3699111],
	[2, 0, 0, 0, 658314, -2955968],
	[0, 0, 2, 0, 213618, -569925],
	[0, 1, 0, 0, -185116, 48888],
	[0, 0, 0, 2, -114332, -3149],
	[2, 0, -2, 0, 58793, 246158],
	[2, -1, -1, 0, 57066, -152138],
	[2, 0, 1, 0, 53322, -170733],
	[2, -1, 0, 0, 45758, -204586],
	[0, 1, -1, 0, -40923, -129620],
	[1, 0, 0, 0, -34720, 108743],
	[0, 1, 1, 0, -30383, 104755],
	[2, 0, 0, -2, 15327, 10321],
	[0, 0, 1, 2, -12528, 0],
	[0, 0, 1, -2, 10980, 79661],
	[4, 0, -1, 0, 10675, -34782],
	[0, 0, 3, 0, 10034, -23210],
	[4, 0, -2, 0, 8548, -21636],
	[2, 1, -1, 0, -7888, 24208],
	[2, 1, 0, 0, -6766, 30824],
	[1, 0, -1, 0, -5163, -8379],
	[1, 1, 0, 0, 4987, -16675],
	[2, -1, 1, 0, 4036, -12831],
	[2, 0, 2, 0, 3994, -10445],
	[4, 0, 0, 0, 3861, -11650],
	[2, 0, -3, 0, 3665, 14403],
	[0, 1, -2, 0, -2689, -7003],
	[2, 0, -1, 2, -2602, 0],
	[2, -1, -2, 0, 2390, 10056],
	[1, 0, 1, 0, -2348, 6322],
	[2, -2, 0, 0, 2236, -9884],
]
# Each row: [D, M, M', F, sum_b (1e-6 deg)]
const _MOON_B := [
	[0, 0, 0, 1, 5128122],
	[0, 0, 1, 1, 280602],
	[0, 0, 1, -1, 277693],
	[2, 0, 0, -1, 173237],
	[2, 0, -1, 1, 55413],
	[2, 0, -1, -1, 46271],
	[2, 0, 0, 1, 32573],
	[0, 0, 2, 1, 17198],
	[2, 0, 1, -1, 9266],
	[0, 0, 2, -1, 8822],
	[2, -1, 0, -1, 8216],
	[2, 0, -2, -1, 4324],
	[2, 0, 1, 1, 4200],
	[2, 1, 0, -1, -3359],
	[2, -1, -1, 1, 2463],
	[2, -1, 0, 1, 2211],
	[2, -1, -1, -1, 2065],
]


## Moon: {lambda, beta (geocentric ecliptic), distance_km, eci (unit vector)} (Meeus ch. 47).
static func moon_position(jd_utc: float) -> Dictionary:
	var t := centuries_tt(jd_utc)
	var lp := 218.3164477 + 481267.88123421 * t - 0.0015786 * t * t + t * t * t / 538841.0 - t * t * t * t / 65194000.0
	var d := 297.8501921 + 445267.1114034 * t - 0.0018819 * t * t + t * t * t / 545868.0 - t * t * t * t / 113065000.0
	var m := 357.5291092 + 35999.0502909 * t - 0.0001536 * t * t + t * t * t / 24490000.0
	var mp := 134.9633964 + 477198.8675055 * t + 0.0087414 * t * t + t * t * t / 69699.0 - t * t * t * t / 14712000.0
	var f := 93.2720950 + 483202.0175233 * t - 0.0036539 * t * t - t * t * t / 3526000.0 + t * t * t * t / 863310000.0
	var a1 := 119.75 + 131.849 * t
	var a2 := 53.09 + 479264.290 * t
	var a3 := 313.45 + 481266.484 * t
	var e := 1.0 - 0.002516 * t - 0.0000074 * t * t

	var sum_l := 0.0
	var sum_r := 0.0
	for row in _MOON_LR:
		var arg := deg_to_rad(row[0] * d + row[1] * m + row[2] * mp + row[3] * f)
		var ecc := pow(e, absi(row[1]))
		sum_l += row[4] * ecc * sin(arg)
		sum_r += row[5] * ecc * cos(arg)
	var sum_b := 0.0
	for row in _MOON_B:
		var arg := deg_to_rad(row[0] * d + row[1] * m + row[2] * mp + row[3] * f)
		sum_b += row[4] * pow(e, absi(row[1])) * sin(arg)

	sum_l += 3958.0 * sin(deg_to_rad(a1)) + 1962.0 * sin(deg_to_rad(lp - f)) + 318.0 * sin(deg_to_rad(a2))
	sum_b += -2235.0 * sin(deg_to_rad(lp)) + 382.0 * sin(deg_to_rad(a3)) \
			+ 175.0 * sin(deg_to_rad(a1 - f)) + 175.0 * sin(deg_to_rad(a1 + f)) \
			+ 127.0 * sin(deg_to_rad(lp - mp)) - 115.0 * sin(deg_to_rad(lp + mp))

	var lambda := fposmod(lp + sum_l / 1.0e6, 360.0)
	var beta := sum_b / 1.0e6
	return {
		"lambda": lambda,
		"beta": beta,
		"distance_km": 385000.56 + sum_r / 1000.0,
		"eci": ecliptic_to_eci(lambda, beta, obliquity_deg(t)),
	}


## Rotation ECI (of date) -> ECEF at a given UTC Julian date: Rz(-GMST).
static func eci_to_ecef_basis(jd_utc: float) -> Basis:
	var theta := deg_to_rad(gmst_deg(jd_utc))
	var c := cos(theta)
	var s := sin(theta)
	var b := Basis()
	b.x = Vector3(c, -s, 0.0) # columns
	b.y = Vector3(s, c, 0.0)
	b.z = Vector3(0.0, 0.0, 1.0)
	return b


## Rotates an ECI vector into ECEF (in double precision, unlike Basis * Vector3 in single builds).
static func eci_to_ecef(v: Vector3, jd_utc: float) -> Array[float]:
	var theta := deg_to_rad(gmst_deg(jd_utc))
	var c := cos(theta)
	var s := sin(theta)
	return [c * v.x + s * v.y, -s * v.x + c * v.y, v.z]


## Moon phase from geocentric directions and distances (Meeus 48.2, 48.3, 48.1).
## Returns {phase_angle_deg (0 = full), illuminated_fraction (0..1), elongation_deg}.
static func moon_phase(sun: Dictionary, moon: Dictionary) -> Dictionary:
	var cos_psi: float = clampf((sun.eci as Vector3).dot(moon.eci), -1.0, 1.0)
	var psi := acos(cos_psi)
	var r: float = sun.distance_km
	var delta: float = moon.distance_km
	var i := atan2(r * sin(psi), delta - r * cos_psi)
	return {
		"phase_angle_deg": rad_to_deg(i),
		"illuminated_fraction": (1.0 + cos(i)) * 0.5,
		"elongation_deg": rad_to_deg(psi),
	}


## Moon visual magnitude vs phase angle (Allen), and illuminance relative to full moon.
static func moon_relative_brightness(phase_angle_deg: float) -> float:
	var i := absf(phase_angle_deg)
	var magnitude := -12.73 + 0.026 * i + 4.0e-9 * pow(i, 4.0)
	return pow(10.0, -0.4 * (magnitude + 12.73))


## Geodetic ECEF position (metres, as 3 doubles) of a latitude/longitude/height (WGS84).
static func lla_to_ecef(lat_deg: float, lon_deg: float, height: float) -> Array[float]:
	const A := 6378137.0
	const E2 := 0.00669437999014
	var lat := deg_to_rad(lat_deg)
	var lon := deg_to_rad(lon_deg)
	var n := A / sqrt(1.0 - E2 * sin(lat) * sin(lat))
	return [(n + height) * cos(lat) * cos(lon), (n + height) * cos(lat) * sin(lon), (n * (1.0 - E2) + height) * sin(lat)]


## Azimuth (degrees clockwise from north) and elevation (degrees) of an ECEF direction,
## seen from a geodetic latitude/longitude.
static func azimuth_elevation(dir_ecef: Vector3, lat_deg: float, lon_deg: float) -> Vector2:
	var lat := deg_to_rad(lat_deg)
	var lon := deg_to_rad(lon_deg)
	var east := Vector3(-sin(lon), cos(lon), 0.0)
	var north := Vector3(-sin(lat) * cos(lon), -sin(lat) * sin(lon), cos(lat))
	var up := Vector3(cos(lat) * cos(lon), cos(lat) * sin(lon), sin(lat))
	var d := dir_ecef.normalized()
	var az := rad_to_deg(atan2(d.dot(east), d.dot(north)))
	return Vector2(fposmod(az, 360.0), rad_to_deg(asin(clampf(d.dot(up), -1.0, 1.0))))


## Precesses a J2000 equatorial unit vector to the mean equator and equinox of date (Meeus 21.2-21.4).
static func precess_from_j2000(v: Vector3, jd_utc: float) -> Vector3:
	var t := centuries_tt(jd_utc)
	var zeta := deg_to_rad((2306.2181 * t + 0.30188 * t * t + 0.017998 * t * t * t) / 3600.0)
	var z := deg_to_rad((2306.2181 * t + 1.09468 * t * t + 0.018203 * t * t * t) / 3600.0)
	var theta := deg_to_rad((2004.3109 * t - 0.42665 * t * t - 0.041833 * t * t * t) / 3600.0)
	var n := v.normalized()
	var ra0 := atan2(n.y, n.x)
	var dec0 := asin(clampf(n.z, -1.0, 1.0))
	var a := cos(dec0) * sin(ra0 + zeta)
	var b := cos(theta) * cos(dec0) * cos(ra0 + zeta) - sin(theta) * sin(dec0)
	var c := sin(theta) * cos(dec0) * cos(ra0 + zeta) + cos(theta) * sin(dec0)
	var ra := atan2(a, b) + z
	var dec := asin(clampf(c, -1.0, 1.0))
	return Vector3(cos(dec) * cos(ra), cos(dec) * sin(ra), sin(dec))


## Rotation J2000 -> equator/equinox of date, as a Basis (columns = precessed axes).
static func precession_basis(jd_utc: float) -> Basis:
	return Basis(precess_from_j2000(Vector3(1, 0, 0), jd_utc),
			precess_from_j2000(Vector3(0, 1, 0), jd_utc),
			precess_from_j2000(Vector3(0, 0, 1), jd_utc)).orthonormalized()


## Unit vector of a right ascension / declination (degrees).
static func radec_to_vector(ra_deg: float, dec_deg: float) -> Vector3:
	var ra := deg_to_rad(ra_deg)
	var dec := deg_to_rad(dec_deg)
	return Vector3(cos(dec) * cos(ra), cos(dec) * sin(ra), sin(dec))
