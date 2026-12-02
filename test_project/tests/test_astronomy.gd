extends SceneTree
## Headless unit test for addons/cesium_godot/atmosphere/astronomy.gd.
## Reference values are the worked examples of Meeus, "Astronomical Algorithms" (2nd ed.)
## plus well-known 2026 lunar phases.
##
##   godot --headless --path test_project --script res://tests/test_astronomy.gd

var _failures := 0


func _initialize() -> void:
	# --- Sidereal time (Meeus examples 12.a and 12.b) ---
	_near("GMST 1987-04-10 0h UT", Astronomy.gmst_deg(2446895.5), 197.693195, 1e-4)
	_near("GMST 1987-04-10 19:21 UT", Astronomy.gmst_deg(2446896.30625), 128.7378734, 1e-4)

	# --- Julian date (Meeus example 7.a: 1957 Oct 4.81 = JD 2436116.31) ---
	var unix_1957 := Time.get_unix_time_from_datetime_string("1957-10-04T19:26:24")
	_near("JD 1957-10-04.81", Astronomy.julian_date_from_unix(unix_1957), 2436116.31, 1e-6)

	# --- Sun (Meeus example 25.a: 1992 Oct 13.0 TD) ---
	var jd_sun := 2448908.5 - Astronomy.DELTA_T / 86400.0 # the functions take UTC
	var sun := Astronomy.sun_position(jd_sun)
	var sun_eci: Vector3 = sun.eci
	_near("Sun apparent longitude", sun.lambda, 199.90895, 0.001)
	_near("Sun right ascension", fposmod(rad_to_deg(atan2(sun_eci.y, sun_eci.x)), 360.0), 198.38083, 0.002)
	_near("Sun declination", rad_to_deg(asin(sun_eci.z)), -7.78507, 0.002)
	_near("Sun distance (AU)", sun.distance_km / Astronomy.AU_KM, 0.99766, 1e-4)

	# --- Moon (Meeus example 47.a: 1992 April 12.0 TD) ---
	var jd_moon := 2448724.5 - Astronomy.DELTA_T / 86400.0
	var moon := Astronomy.moon_position(jd_moon)
	var moon_eci: Vector3 = moon.eci
	_near("Moon longitude (truncated series)", moon.lambda, 133.162655, 0.02)
	_near("Moon latitude (truncated series)", moon.beta, -3.229126, 0.01)
	_near("Moon distance km (truncated series)", moon.distance_km, 368409.7, 30.0)
	_near("Moon right ascension", fposmod(rad_to_deg(atan2(moon_eci.y, moon_eci.x)), 360.0), 134.688470, 0.02)
	_near("Moon declination", rad_to_deg(asin(moon_eci.z)), 13.768368, 0.02)

	# --- Moon illuminated fraction (Meeus example 48.a: 1992 April 12.0 TD, k = 0.6786) ---
	var phase := Astronomy.moon_phase(Astronomy.sun_position(jd_moon), moon)
	_near("Moon illuminated fraction 1992-04-12", phase.illuminated_fraction, 0.6786, 0.002)

	# --- 2026 phases: total lunar eclipse 2026-03-03 ~11:33 UTC (full), annular solar eclipse 2026-02-17 ~12:01 UTC (new) ---
	_phase_at("2026-03-03T11:33:00", 0.995, 1.0)
	_phase_at("2026-02-17T12:01:00", 0.0, 0.005)

	# --- Bilbao, solstice noon: elevation ~ 90 - 43.26 + 23.44, sun slightly east of south before solar noon (~12:13 UTC) ---
	var jd_bilbao := Astronomy.julian_date_from_unix(Time.get_unix_time_from_datetime_string("2026-06-21T12:00:00"))
	var sun_b := Astronomy.sun_position(jd_bilbao)
	var e := Astronomy.eci_to_ecef(sun_b.eci, jd_bilbao)
	var az_el := Astronomy.azimuth_elevation(Vector3(e[0], e[1], e[2]), 43.263, -2.935)
	_near("Bilbao 2026-06-21 12:00Z sun elevation", az_el.y, 70.0, 0.3)
	_near("Bilbao 2026-06-21 12:00Z sun azimuth", az_el.x, 171.0, 2.0)
	# Sunrise at Bilbao on 2026-12-21 is ~08:39 local (UTC+1) = 07:39 UTC: the sun is at the horizon
	jd_bilbao = Astronomy.julian_date_from_unix(Time.get_unix_time_from_datetime_string("2026-12-21T07:39:00"))
	sun_b = Astronomy.sun_position(jd_bilbao)
	e = Astronomy.eci_to_ecef(sun_b.eci, jd_bilbao)
	az_el = Astronomy.azimuth_elevation(Vector3(e[0], e[1], e[2]), 43.263, -2.935)
	_near("Bilbao 2026-12-21 sunrise elevation (refraction ~ -0.83)", az_el.y, -0.83, 0.5)

	# --- Precession (Meeus example 21.b: theta Persei, J2000 position already moved by its proper motion, to JD 2462088.69) ---
	var jd_prec := 2462088.69 - Astronomy.DELTA_T / 86400.0
	var p := Astronomy.precess_from_j2000(Astronomy.radec_to_vector(41.054063, 49.227750), jd_prec)
	_near("Precession RA (theta Persei, 2028)", fposmod(rad_to_deg(atan2(p.y, p.x)), 360.0), 41.547214, 0.0005)
	_near("Precession Dec (theta Persei, 2028)", rad_to_deg(asin(p.z)), 49.348483, 0.0005)

	# --- Frames: a star at RA = local sidereal time, Dec 0, is due south at 90 - latitude ---
	var jd_frame := Astronomy.julian_date_from_unix(Time.get_unix_time_from_datetime_string("2026-06-22T00:30:00"))
	var lst := Astronomy.gmst_deg(jd_frame) + (-2.935)
	var star_ecef := Astronomy.eci_to_ecef_basis(jd_frame) * Astronomy.radec_to_vector(lst, 0.0)
	var meridian := Astronomy.azimuth_elevation(star_ecef, 43.263, -2.935)
	_near("Meridian star azimuth", meridian.x, 180.0, 0.01)
	_near("Meridian star elevation", meridian.y, 90.0 - 43.263, 0.01)

	# --- Polaris (J2000 RA 37.9529, Dec 89.2641) through the georeference's engine frame ---
	var georef = ClassDB.instantiate("CesiumGeoreference")
	if georef != null:
		georef.set_origin_lla(43.263, -2.935, 1500.0)
		var j2000_to_engine: Basis = georef.get_ecef_to_engine_basis() * Astronomy.eci_to_ecef_basis(jd_frame) * Astronomy.precession_basis(jd_frame)
		var polaris: Vector3 = j2000_to_engine * Astronomy.radec_to_vector(37.9529, 89.2641)
		# Engine frame: X = east, Y = up, Z = south
		var el := rad_to_deg(asin(polaris.y))
		var az := fposmod(rad_to_deg(atan2(polaris.x, -polaris.z)), 360.0)
		_near("Polaris elevation in engine frame (~ latitude)", el, 43.263, 0.8)
		_near("Polaris azimuth in engine frame (~ north)", wrapf(az, -180.0, 180.0), 0.0, 1.1)
		georef.free()
	else:
		print("[astronomy] skip  Polaris engine-frame check (extension not loaded)")

	print("[astronomy] %s (%d failure(s))" % ["PASS" if _failures == 0 else "FAIL", _failures])
	quit(0 if _failures == 0 else 1)


func _phase_at(iso: String, lo: float, hi: float) -> void:
	var jd := Astronomy.julian_date_from_unix(Time.get_unix_time_from_datetime_string(iso))
	var k: float = Astronomy.moon_phase(Astronomy.sun_position(jd), Astronomy.moon_position(jd)).illuminated_fraction
	var ok := k >= lo and k <= hi
	if not ok:
		_failures += 1
	print("[astronomy] %s %-45s %.5f  expected [%.3f, %.3f]" % ["ok  " if ok else "FAIL", "Moon illuminated fraction " + iso, k, lo, hi])


func _near(label: String, value: float, expected: float, tolerance: float) -> void:
	var ok := absf(value - expected) <= tolerance
	if not ok:
		_failures += 1
	print("[astronomy] %s %-45s %.6f  expected %.6f +- %s" % ["ok  " if ok else "FAIL", label, value, expected, tolerance])
