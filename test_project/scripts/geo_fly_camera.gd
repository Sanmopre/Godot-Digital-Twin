class_name GeoFlyCamera
extends GeoCamera
## Test-project camera: the addon's GeoCamera (floating origin, free-fly controls,
## time keys) plus a HUD and command-line options for automated runs.
##
## Command-line options (after `--`):
##   --lat=43.26 --lon=-2.93 --height=1500 --heading=0 --pitch=-30
##   --screenshot=user://shot.png --screenshot-after=20   (save a frame and quit)
##   --fly=<m/s>   move forward automatically (exercises origin shifting)
##   --turn=<deg/s>   turn (heading) automatically (exercises cloud reprojection)
##   --time=2026-06-21T19:30:00 --time-scale=600   (read by CelestialClock)
##   --no-vsync    uncapped frame rate (performance checks)
##   --ap=0..1     aerial perspective strength (0 = off)

var _screenshot_path := ""
var _screenshot_after := -1.0
var _auto_fly_speed := 0.0
var _auto_turn_speed := 0.0
var _elapsed := 0.0
var _hud: Label
var _ap_strength := -1.0


func _ready() -> void:
	_parse_cmdline()
	if fallback_sun_light == null:
		fallback_sun_light = _find_light(get_tree().current_scene if get_tree().current_scene else get_parent())
	super._ready()
	_make_hud()


func _parse_cmdline() -> void:
	for arg in OS.get_cmdline_user_args():
		var parts := arg.trim_prefix("--").split("=", true, 1)
		if parts.size() != 2:
			continue
		match parts[0]:
			"lat": latitude = parts[1].to_float()
			"lon": longitude = parts[1].to_float()
			"height": height = parts[1].to_float()
			"heading": heading = parts[1].to_float()
			"pitch": pitch = parts[1].to_float()
			"screenshot": _screenshot_path = parts[1]
			"screenshot-after": _screenshot_after = parts[1].to_float()
			"fly": _auto_fly_speed = parts[1].to_float()
			"turn": _auto_turn_speed = parts[1].to_float()
			"ap": _ap_strength = parts[1].to_float()
	if "--no-vsync" in OS.get_cmdline_user_args():
		DisplayServer.window_set_vsync_mode(DisplayServer.VSYNC_DISABLED)


func _process(delta: float) -> void:
	_elapsed += delta
	if _auto_fly_speed != 0.0:
		move_local(Vector3(0.0, 0.0, _auto_fly_speed * delta))
	if _auto_turn_speed != 0.0:
		heading = fposmod(heading + _auto_turn_speed * delta, 360.0)
	if _ap_strength >= 0.0:
		var atmosphere := get_tree().get_first_node_in_group(&"atmosphere")
		if atmosphere != null:
			atmosphere.set("aerial_perspective_strength", _ap_strength)
	super._process(delta)
	_update_hud()
	if _screenshot_after >= 0.0 and _elapsed >= _screenshot_after:
		_screenshot_after = -1.0
		_save_screenshot()


func _find_light(node: Node) -> DirectionalLight3D:
	if node == null:
		return null
	if node is DirectionalLight3D:
		return node
	for child in node.get_children():
		var found := _find_light(child)
		if found:
			return found
	return null


func _make_hud() -> void:
	var layer := CanvasLayer.new()
	add_child(layer)
	_hud = Label.new()
	_hud.position = Vector2(10, 10)
	_hud.add_theme_color_override("font_outline_color", Color.BLACK)
	_hud.add_theme_constant_override("outline_size", 4)
	layer.add_child(_hud)
	RenderingServer.viewport_set_measure_render_time(get_viewport().get_viewport_rid(), true)


func _update_hud() -> void:
	if _hud == null:
		return
	var tiles := 0
	var visible_tiles := 0
	for tileset in tilesets:
		if tileset == null:
			continue
		for child in tileset.get_children():
			if child is MeshInstance3D:
				tiles += 1
				if child.visible:
					visible_tiles += 1
	var text := "lat %.5f  lon %.5f  h %.0f m  heading %.0f  pitch %.0f\nspeed x%.2f  tiles %d visible / %d  fps %d\nRMB look, WASD move, Q/E down/up, Shift fast, wheel speed" % [
		latitude, longitude, height, heading, pitch, speed_factor, visible_tiles, tiles, Engine.get_frames_per_second()]
	var clock := get_tree().get_first_node_in_group(&"celestial_clock") as CelestialClock
	var lights := get_tree().get_first_node_in_group(&"celestial_lights") as CelestialLights
	if clock != null and lights != null:
		text += "\n%s  x%.0f   sun az %.1f el %.1f   moon az %.1f el %.1f  lit %.0f%%\nPgUp/PgDn +-1 h, Home time-lapse" % [
			clock.get_utc_string(), clock.time_scale,
			lights.sun_azimuth_elevation.x, lights.sun_azimuth_elevation.y,
			lights.moon_azimuth_elevation.x, lights.moon_azimuth_elevation.y,
			100.0 * float(lights.moon_phase.get("illuminated_fraction", 0.0))]
	# Performance: where the frame goes (see performance.md)
	var vp := get_viewport().get_viewport_rid()
	text += "\nframe %.1f ms  gpu %.1f ms  cpu render %.1f ms  draws %d  objects %d" % [
		1000.0 / maxf(Engine.get_frames_per_second(), 1.0),
		RenderingServer.viewport_get_measured_render_time_gpu(vp),
		RenderingServer.viewport_get_measured_render_time_cpu(vp) + RenderingServer.get_frame_setup_time_cpu(),
		Performance.get_monitor(Performance.RENDER_TOTAL_DRAW_CALLS_IN_FRAME),
		Performance.get_monitor(Performance.RENDER_TOTAL_OBJECTS_IN_FRAME)]
	for tileset in tilesets:
		if tileset != null:
			var st: Dictionary = tileset.get_frame_stats()
			text += "\ntileset: view %.1f  load %.1f  nodes %.1f  origin %.1f ms  created %d  queue %d" % [
				st.view_ms, st.load_ms, st.nodes_ms, st.origin_ms, st.tiles_created, st.load_queue]
			break
	var atmosphere := get_tree().get_first_node_in_group(&"atmosphere") as Atmosphere
	if atmosphere != null and atmosphere.is_active():
		# EV100 of the scene: log2(E / 2.5) for an incident-light meter
		text += "\nilluminance %s lux  EV100 %.1f" % [
			String.num(atmosphere.scene_illuminance_lux, 4 if atmosphere.scene_illuminance_lux < 1.0 else 0),
			log(maxf(atmosphere.scene_illuminance_lux, 1e-9) / 2.5) / log(2.0)]
	_hud.text = text


func _save_screenshot() -> void:
	await RenderingServer.frame_post_draw
	var image := get_viewport().get_texture().get_image()
	var path := ProjectSettings.globalize_path(_screenshot_path)
	var err := image.save_png(path)
	print("[GeoFlyCamera] screenshot ", path, " -> ", error_string(err))
	get_tree().quit(0 if err == OK else 1)
