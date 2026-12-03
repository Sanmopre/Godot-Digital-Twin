class_name GeoViewCamera
extends Camera3D
## A georeferenced camera for multi-view rendering: add as many as you want, each in its own
## viewport (a SubViewport sharing the main World3D, shown with a SubViewportContainer or a
## ViewportTexture), at any position and angle, with a symmetric or an off-axis frustum.
##
## Placement, one of:
##   * geodetic: latitude / longitude / height (metres above the WGS84 ellipsoid) and
##     heading / pitch / roll relative to north and the local horizon;
##   * attached: set `anchor` (a GeoCamera, another GeoViewCamera, a vehicle node...).
##     `anchor_offset` (metres: x right, y up, z forward) and heading / pitch / roll are then
##     relative to the anchor: display channels of one eyepoint, a chase camera...
##     latitude / longitude / height are updated to where the camera ends up.
##
## The scene keeps one floating origin. A GeoCamera drives it if there is one; otherwise set
## `drive_origin` on one geodetic GeoViewCamera, or leave the CesiumGeoreference origin fixed.
## Other cameras are placed relative to the origin in double precision; keep them within a few
## tens of kilometres of it (32-bit engine coordinates: about 1 mm at 10 km, 1 cm at 100 km).
##
## Tiles: GeoViews updates every tileset with all the cameras that render this frame (current
## camera of an updating viewport, `select_tiles` on), so each view gets the detail it needs.
## Haze (aerial perspective) and the volumetric clouds are computed per camera. The sky dome
## and the exposure are computed for the origin: cameras far from it or at very different
## heights see the origin's sky.

const WGS84_A := 6378137.0
const WGS84_E2 := 0.00669437999014

enum FrustumMode {
	## Camera3D's own projection (fov, keep_aspect, or orthogonal).
	SYMMETRIC,
	## Off-axis: left / right / bottom / top angles from the view axis.
	ASYMMETRIC,
}

## Optional. Empty = the anchor's georeference, or the first CesiumGeoreference in the tree.
@export var georeference: CesiumGeoreference
## Tilesets this camera loads tiles for. Empty = every Cesium3DTileset under the georeference.
@export var tilesets: Array[Cesium3DTileset] = []
## Include this camera in tile selection (off: it sees only the tiles other cameras load).
@export var select_tiles := true

@export_group("Placement")
## Follow this node: position and angles become relative to it.
@export var anchor: Node3D
## Move the floating origin to this camera every frame (geodetic placement only; use one per
## scene, and none when a GeoCamera is present).
@export var drive_origin := false
@export var latitude := 43.2630
@export var longitude := -2.9350
## Metres above the WGS84 ellipsoid.
@export var height := 1500.0
## Degrees clockwise from north, or from the anchor's forward direction.
@export var heading := 0.0
## Degrees, positive looks up.
@export_range(-90.0, 90.0) var pitch := 0.0
## Degrees, positive turns the right side down.
@export_range(-180.0, 180.0) var roll := 0.0
## Metres in the anchor's frame: x right, y up, z forward.
@export var anchor_offset := Vector3.ZERO

@export_group("Frustum")
@export var frustum_mode := FrustumMode.SYMMETRIC
## Degrees from the view axis to each edge (asymmetric mode). An edge on the other side of the
## axis takes a negative angle. Camera3D.keep_aspect picks the pair that is kept exactly
## (KEEP_HEIGHT: bottom / top); the other pair follows the viewport's aspect ratio: make it
## get_frustum_aspect() to honour all four.
@export_range(-89.0, 89.0) var left_angle := 30.0
@export_range(-89.0, 89.0) var right_angle := 30.0
@export_range(-89.0, 89.0) var bottom_angle := 20.0
@export_range(-89.0, 89.0) var top_angle := 20.0

@export_group("Clip planes")
## Set near/far from the height: far reaches the horizon plus `max_terrain_height` beyond it.
@export var auto_clip_planes := true
@export var max_terrain_height := 9000.0

var _warned_aspect := false


func _init() -> void:
	near = 1.0
	far = 3.0e6


func _ready() -> void:
	add_to_group(GeoViews.GROUP)
	GeoViews.ensure(get_tree())
	if georeference == null and anchor != null and anchor.get(&"georeference") is CesiumGeoreference:
		georeference = anchor.get(&"georeference")
	if georeference == null:
		var found := get_tree().root.find_children("*", "CesiumGeoreference", true, false)
		if not found.is_empty():
			georeference = found[0]
	if tilesets.is_empty() and georeference != null:
		for child in georeference.find_children("*", "Cesium3DTileset", true, false):
			tilesets.append(child)
	place()


## Moves the camera to latitude / longitude (degrees) and height (metres). Geodetic placement.
func set_lla(lat: float, lon: float, h: float) -> void:
	latitude = clampf(lat, -89.9999, 89.9999)
	longitude = wrapf(lon, -180.0, 180.0)
	height = h


## Sets the view angles in degrees (relative to the anchor when there is one).
func set_view(new_heading: float, new_pitch: float, new_roll := 0.0) -> void:
	heading = fposmod(new_heading, 360.0)
	pitch = clampf(new_pitch, -90.0, 90.0)
	roll = wrapf(new_roll, -180.0, 180.0)


## Off-axis frustum, degrees from the view axis to each edge.
func set_frustum_angles(left: float, right: float, bottom: float, top: float) -> void:
	frustum_mode = FrustumMode.ASYMMETRIC
	left_angle = left
	right_angle = right
	bottom_angle = bottom
	top_angle = top


## Width / height of the asymmetric frustum: size the viewport with it to honour all four angles.
func get_frustum_aspect() -> float:
	var horizontal := tan(deg_to_rad(left_angle)) + tan(deg_to_rad(right_angle))
	var vertical := tan(deg_to_rad(bottom_angle)) + tan(deg_to_rad(top_angle))
	return horizontal / maxf(vertical, 1e-6)


## Latitude, longitude (degrees) and height (metres) of the camera, in double precision.
func get_lla() -> PackedFloat64Array:
	return PackedFloat64Array([latitude, longitude, height])


## Applies the placement and the frustum. Called every frame by GeoViews.
func place() -> void:
	if georeference == null:
		return
	if anchor != null and is_instance_valid(anchor):
		_place_attached()
	else:
		_place_geodetic()
	_apply_frustum()


func _place_attached() -> void:
	var a := anchor.global_transform.orthonormalized()
	var pos := a.origin + a.basis * Vector3(anchor_offset.x, anchor_offset.y, -anchor_offset.z)
	var rotation_offset := Basis(Vector3.UP, deg_to_rad(-heading)) * Basis(Vector3.RIGHT, deg_to_rad(pitch)) \
			* Basis(Vector3.FORWARD, deg_to_rad(roll))
	global_transform = Transform3D(a.basis * rotation_offset, pos)
	# Report where the camera is (double precision: origin ECEF + offset)
	var offset := georeference.get_tx_engine_to_ecef().basis * pos
	var lla := ecef_to_lla(georeference.get_ecef_x() + offset.x, georeference.get_ecef_y() + offset.y,
			georeference.get_ecef_z() + offset.z)
	latitude = lla[0]
	longitude = lla[1]
	height = lla[2]


func _place_geodetic() -> void:
	if drive_origin:
		georeference.set_origin_lla(latitude, longitude, height)
	var ecef := lla_to_ecef(latitude, longitude, height)
	# Offset from the origin in double precision, then into the (rotated) engine frame
	var delta := Vector3(ecef[0] - georeference.get_ecef_x(), ecef[1] - georeference.get_ecef_y(),
			ecef[2] - georeference.get_ecef_z())
	var ecef_to_engine := georeference.get_tx_ecef_to_engine().basis
	var pos := ecef_to_engine * delta
	var lat := deg_to_rad(latitude)
	var lon := deg_to_rad(longitude)
	var east := (ecef_to_engine * Vector3(-sin(lon), cos(lon), 0.0)).normalized()
	var north := (ecef_to_engine * Vector3(-sin(lat) * cos(lon), -sin(lat) * sin(lon), cos(lat))).normalized()
	var up := (ecef_to_engine * Vector3(cos(lat) * cos(lon), cos(lat) * sin(lon), sin(lat))).normalized()
	var h := deg_to_rad(heading)
	var p := deg_to_rad(pitch)
	var forward := ((east * sin(h) + north * cos(h)) * cos(p) + up * sin(p)).normalized()
	# Straight up or down: heading picks the screen's up direction instead
	var side_ref := up if absf(pitch) < 89.9 else -(east * sin(h) + north * cos(h)) * signf(pitch)
	var right := forward.cross(side_ref).normalized()
	var cam_up := right.cross(forward).normalized()
	global_transform = Transform3D(Basis(right, cam_up, -forward) * Basis(Vector3.FORWARD, deg_to_rad(roll)), pos)


func _apply_frustum() -> void:
	if auto_clip_planes:
		const R := 6371000.0
		var h := maxf(height, 1.0)
		var horizon := sqrt(h * (2.0 * R + h)) + sqrt(2.0 * R * maxf(max_terrain_height, 0.0))
		far = maxf(horizon * 1.05, 20000.0)
		near = clampf(h * 0.0007, 0.5, 200.0)
	if frustum_mode == FrustumMode.ASYMMETRIC:
		var tl := tan(deg_to_rad(left_angle))
		var tr := tan(deg_to_rad(right_angle))
		var tb := tan(deg_to_rad(bottom_angle))
		var tt := tan(deg_to_rad(top_angle))
		if tl + tr <= 1e-4 or tb + tt <= 1e-4:
			return
		var size := near * ((tl + tr) if keep_aspect == KEEP_WIDTH else (tb + tt))
		set_frustum(size, Vector2(near * (tr - tl) * 0.5, near * (tt - tb) * 0.5), near, far)
		_check_aspect()
	elif projection == PROJECTION_FRUSTUM:
		projection = PROJECTION_PERSPECTIVE


func _check_aspect() -> void:
	if _warned_aspect:
		return
	var size := get_viewport().get_visible_rect().size
	if size.y < 1.0:
		return
	var wanted := get_frustum_aspect()
	if absf(size.x / size.y / wanted - 1.0) > 0.01:
		_warned_aspect = true
		push_warning("GeoViewCamera %s: viewport aspect %.3f, frustum angles need %.3f; the %s angles follow the viewport." % [
			name, size.x / size.y, wanted, "bottom/top" if keep_aspect == KEEP_WIDTH else "left/right"])


static func lla_to_ecef(lat_deg: float, lon_deg: float, h: float) -> PackedFloat64Array:
	var lat := deg_to_rad(lat_deg)
	var lon := deg_to_rad(lon_deg)
	var n := WGS84_A / sqrt(1.0 - WGS84_E2 * sin(lat) * sin(lat))
	return PackedFloat64Array([(n + h) * cos(lat) * cos(lon), (n + h) * cos(lat) * sin(lon),
			(n * (1.0 - WGS84_E2) + h) * sin(lat)])


## ECEF (metres) to latitude, longitude (degrees) and ellipsoid height (metres).
static func ecef_to_lla(x: float, y: float, z: float) -> PackedFloat64Array:
	var p := sqrt(x * x + y * y)
	var lon := atan2(y, x)
	var lat := atan2(z, p * (1.0 - WGS84_E2))
	var h := 0.0
	for i in 5:
		var s := sin(lat)
		var n := WGS84_A / sqrt(1.0 - WGS84_E2 * s * s)
		if absf(cos(lat)) > 1e-9:
			h = p / cos(lat) - n
		else:
			h = absf(z) - n * (1.0 - WGS84_E2)
		lat = atan2(z, p * (1.0 - WGS84_E2 * n / (n + h)))
	return PackedFloat64Array([rad_to_deg(lat), rad_to_deg(lon), h])
