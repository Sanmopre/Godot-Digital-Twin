extends Node
## Multi-view demo: the Huelva scene (cdb_tileset.tscn) with GeoViewCameras in extra viewports.
##
##   * bottom strip: three display channels attached to the fly camera, with off-axis frustums
##     that together cover 120 x 30 degrees (left -60..-20, centre -20..20, right 20..60);
##     the three images join without a seam or a gap.
##   * top right: an independent camera at a fixed place, looking at the start position.
##
## Fly with the main view as usual (GeoFlyCamera); the channels follow it.
## Command-line options of GeoFlyCamera also apply (e.g. --screenshot=... --screenshot-after=20),
## plus --tower-heading=<deg> for the fixed camera and --no-views (main view only, to compare).

const SCENE := preload("res://scenes/cdb_tileset.tscn")
const STRIP_HEIGHT := 170
const VERTICAL_HALF_ANGLE := 15.0
const CHANNELS := [
	# name, left angle, right angle (degrees from the view axis)
	["Left", 60.0, -20.0],
	["Centre", 20.0, 20.0],
	["Right", -20.0, 60.0],
]


func _ready() -> void:
	var world := SCENE.instantiate()
	add_child(world)
	var fly := world.find_child("GeoFlyCamera", true, false) as GeoCamera
	var args := OS.get_cmdline_user_args()
	if "--no-views" in args:
		return
	var tower_heading := 320.0
	for arg in args:
		if arg.begins_with("--tower-heading="):
			tower_heading = arg.get_slice("=", 1).to_float()

	var layer := CanvasLayer.new()
	add_child(layer)

	# Bottom strip: the channels, each viewport sized to its frustum's aspect ratio
	var strip := HBoxContainer.new()
	strip.add_theme_constant_override("separation", 0)
	strip.set_anchors_and_offsets_preset(Control.PRESET_CENTER_BOTTOM, Control.PRESET_MODE_KEEP_SIZE)
	strip.grow_horizontal = Control.GROW_DIRECTION_BOTH
	strip.grow_vertical = Control.GROW_DIRECTION_BEGIN
	layer.add_child(strip)
	for channel in CHANNELS:
		var cam := GeoViewCamera.new()
		cam.name = "Channel" + channel[0]
		cam.anchor = fly
		cam.set_frustum_angles(channel[1], channel[2], VERTICAL_HALF_ANGLE, VERTICAL_HALF_ANGLE)
		var size := Vector2i(roundi(STRIP_HEIGHT * cam.get_frustum_aspect()), STRIP_HEIGHT)
		strip.add_child(_view_box(cam, size))

	# Top right: a fixed camera south-east of the start, 600 m up, looking back at it
	var tower := GeoViewCamera.new()
	tower.name = "TowerCamera"
	tower.set_lla(fly.latitude - 0.02, fly.longitude + 0.025, 600.0)
	tower.set_view(tower_heading, -12.0)
	tower.fov = 50.0
	var corner := _view_box(tower, Vector2i(400, 225))
	corner.set_anchors_and_offsets_preset(Control.PRESET_TOP_RIGHT, Control.PRESET_MODE_KEEP_SIZE, 10)
	corner.grow_horizontal = Control.GROW_DIRECTION_BEGIN
	layer.add_child(corner)


## A SubViewport (sharing the main World3D) showing `cam`, in a container of `size` pixels.
func _view_box(cam: Camera3D, size: Vector2i) -> Control:
	var container := SubViewportContainer.new()
	container.custom_minimum_size = size
	container.size = size
	var viewport := SubViewport.new()
	viewport.size = size
	viewport.render_target_update_mode = SubViewport.UPDATE_ALWAYS
	viewport.audio_listener_enable_3d = false
	viewport.add_child(cam)
	container.add_child(viewport)
	return container
