extends SceneTree
## Headless test of the multi-view cameras (GeoViewCamera + GeoViews):
##   * a geodetic camera drives the floating origin and sits at the engine origin;
##   * a second geodetic camera 1 km north and 100 m higher lands at the right engine
##     offset (double precision placement), and its east / up axes match the local frame;
##   * a camera attached to it with an offset and a heading reports a consistent latitude /
##     longitude / height;
##   * an off-axis frustum gets the projection extents it asked for;
##   * the tileset, updated by GeoViews with both viewports, shows tiles.
##
## Usage (exit code 0 = pass, 1 = fail):
##   godot --headless --path test_project --script res://tests/test_multiview.gd

const TILESET := "res://tilesets/sample_city/tileset.json"
const LAT := 39.7392
const LON := -104.9903
const TIMEOUT_S := 20.0

var _main: GeoViewCamera
var _north: GeoViewCamera
var _attached: GeoViewCamera
var _tileset: Cesium3DTileset
var _elapsed := 0.0
var _failures: Array[String] = []


func _initialize() -> void:
	if not ClassDB.class_exists("Cesium3DTileset"):
		print("[multiview] FAIL: GDExtension not loaded")
		quit(1)
		return
	var scene := Node3D.new()
	root.add_child(scene)
	var georeference := CesiumGeoreference.new()
	scene.add_child(georeference)
	georeference.set_origin_lla(LAT, LON, 1800.0)
	_tileset = Cesium3DTileset.new()
	_tileset.url = TILESET
	georeference.add_child(_tileset)

	_main = _camera_in_viewport(scene, "Main")
	_main.drive_origin = true
	_main.set_lla(LAT, LON, 1800.0)
	_main.set_view(0.0, -10.0)

	# 1 km north (meridian radius of curvature at this latitude), 100 m higher
	_north = _camera_in_viewport(scene, "North")
	var lat := deg_to_rad(LAT)
	var radius_m := GeoViewCamera.WGS84_A * (1.0 - GeoViewCamera.WGS84_E2) / pow(1.0 - GeoViewCamera.WGS84_E2 * sin(lat) * sin(lat), 1.5)
	_north.set_lla(LAT + rad_to_deg(1000.0 / (radius_m + 1800.0)), LON, 1900.0)
	_north.set_view(90.0, 0.0)

	_attached = _camera_in_viewport(scene, "Attached")
	_attached.anchor = _north
	_attached.anchor_offset = Vector3(0.0, 0.0, 50.0) # 50 m ahead of the north camera (east)
	_attached.set_frustum_angles(40.0, -10.0, 10.0, 20.0)


func _camera_in_viewport(parent: Node, name: String) -> GeoViewCamera:
	var viewport := SubViewport.new()
	viewport.size = Vector2i(320, 180)
	viewport.render_target_update_mode = SubViewport.UPDATE_ALWAYS
	parent.add_child(viewport)
	var cam := GeoViewCamera.new()
	cam.name = name
	viewport.add_child(cam)
	return cam


func _process(delta: float) -> bool:
	_elapsed += delta
	var tiles := 0
	for child in _tileset.get_children():
		if child is Node3D and child.visible and child.get_class() == "Cesium3DTile":
			tiles += 1
	if tiles == 0 and _elapsed < TIMEOUT_S:
		return false
	_check(tiles > 0, "tiles shown: %d" % tiles)

	# A few cm: CesiumGeoreference converts its origin with a rounded WGS84 semi-minor axis
	# (6.3567523e6 m), GeoViewCamera with the exact ellipsoid the tiles use
	_check(_main.global_position.length() < 0.05, "origin camera at the engine origin: %s" % _main.global_position)
	var offset := _north.global_position
	# Local frame at the origin: +Y up, north is -Z (east-up-south)
	_check(absf(offset.length() - Vector3(0.0, 100.0, -1000.0).length()) < 0.5, "north camera distance %.3f m" % offset.length())
	_check(absf(-offset.z - 1000.0) < 1.0 and absf(offset.y - (100.0 - 1000.0 * 1000.0 / 12.74e6)) < 0.5,
			"north camera offset %s" % offset)
	var forward := -_north.global_transform.basis.z
	_check(forward.dot(Vector3.RIGHT) > 0.999, "north camera looks east: %s" % forward)

	var lla := _attached.get_lla()
	_check(absf(lla[0] - _north.latitude) < 1e-6 and lla[1] > _north.longitude and absf(lla[2] - 1900.0) < 0.5,
			"attached camera lla %.7f %.7f %.2f" % [lla[0], lla[1], lla[2]])
	var east_m := deg_to_rad(lla[1] - _north.longitude) * 6.39e6 * cos(deg_to_rad(lla[0]))
	_check(absf(east_m - 50.0) < 0.5, "attached camera %.2f m east of its anchor" % east_m)

	var p := _attached.get_camera_projection()
	var c0: Vector4 = p[0]
	var c1: Vector4 = p[1]
	var c2: Vector4 = p[2]
	var half_w := 1.0 / c0.x
	var half_h := 1.0 / c1.y
	var left := c2.x * half_w - half_w
	var right := c2.x * half_w + half_w
	var bottom := c2.y * half_h - half_h
	var top := c2.y * half_h + half_h
	_check(absf(top - tan(deg_to_rad(20.0))) < 1e-3 and absf(bottom + tan(deg_to_rad(10.0))) < 1e-3,
			"frustum top/bottom %.4f %.4f" % [top, bottom])
	# KEEP_HEIGHT: left/right follow the viewport (16:9), centred where the angles put them
	_check(absf((left + right) * 0.5 - (tan(deg_to_rad(-10.0)) - tan(deg_to_rad(40.0))) * 0.5) < 1e-3,
			"frustum centre %.4f" % ((left + right) * 0.5))

	print("[multiview] %s" % ("PASS" if _failures.is_empty() else "FAIL: " + ", ".join(_failures)))
	quit(0 if _failures.is_empty() else 1)
	return true


func _check(ok: bool, what: String) -> void:
	print("[multiview] %s %s" % ["ok  " if ok else "FAIL", what])
	if not ok:
		_failures.append(what)
