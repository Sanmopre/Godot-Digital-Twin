class_name GeoViews
extends Node
## Keeps the georeferenced cameras of a scene in step, once per frame.
##
## Every GeoCamera and GeoViewCamera joins the "geo_cameras" group; the first one to enter
## the tree adds one GeoViews node under the root. Each frame, after the cameras and the
## scripts moving them (process priority 50) and before CelestialLights (100), Atmosphere
## (110) and VolumetricClouds (120) read the engine frame, it:
##   1. moves the floating origin to the GeoViewCamera that drives it (if any),
##   1b. calls `place_on_origin()` on the nodes of the PLACERS group: whatever places nodes
##      from geodetic or ECEF positions (vehicles...) does it there, once the origin is final
##      and before cameras attached to those nodes are placed (else they would follow last
##      frame's position: a lag of one frame, and jitter as frame times vary),
##   2. places every GeoViewCamera (anchors before the cameras attached to them),
##   3. updates each Cesium3DTileset once with all the cameras that render it, so the tiles
##      selected and loaded serve every viewport.

const GROUP := &"geo_cameras"
## Nodes with a `place_on_origin()` method, called after the origin moved, before the cameras.
const PLACERS := &"geo_placers"

static var _instance: GeoViews
static var _warned_origin := false


## Adds the GeoViews node to the tree if there is none (deferred: the root may be busy).
static func ensure(tree: SceneTree) -> void:
	if tree == null or is_instance_valid(_instance):
		return
	_instance = GeoViews.new()
	_instance.name = &"GeoViews"
	tree.root.add_child.call_deferred(_instance)


func _init() -> void:
	process_priority = 50


func _process(_delta: float) -> void:
	update(get_tree())


## Places the GeoViewCameras and updates the tilesets now. Called every frame by the
## GeoViews node; GeoCamera.apply_now() also calls it for an immediate update.
static func update(tree: SceneTree) -> void:
	if tree == null:
		return
	var cameras: Array[Node] = []
	for node in tree.get_nodes_in_group(GROUP):
		if node is Camera3D and node.is_inside_tree() and node.is_node_ready():
			cameras.append(node)

	# 1. Origin drivers first: every other camera is placed relative to the origin
	var drivers := 0
	for cam in cameras:
		if cam is GeoCamera:
			drivers += 1 # moves the origin itself, in its own _process
		elif cam is GeoViewCamera and cam.drive_origin and cam.anchor == null:
			drivers += 1
			cam.place()
	if drivers > 1 and not _warned_origin:
		_warned_origin = true
		push_warning("GeoViews: %d cameras move the floating origin (GeoCamera or GeoViewCamera.drive_origin); keep one." % drivers)

	# 1b. Nodes placed relative to the origin, which cameras may be attached to
	tree.call_group_flags(SceneTree.GROUP_CALL_DEFAULT, PLACERS, &"place_on_origin")

	# 2. Every GeoViewCamera, anchors first
	var placed := {}
	for cam in cameras:
		if cam is GeoViewCamera:
			_place(cam, placed, 0)

	# 3. One tile selection per tileset with all the cameras that render it
	var by_tileset := {}
	for cam in cameras:
		if not _renders(cam):
			continue
		for tileset in cam.tilesets:
			if tileset == null or not is_instance_valid(tileset):
				continue
			if not by_tileset.has(tileset):
				by_tileset[tileset] = []
			by_tileset[tileset].append(cam)
	for tileset in by_tileset:
		tileset.update_tileset_views(by_tileset[tileset])


static func _place(cam: GeoViewCamera, placed: Dictionary, depth: int) -> void:
	if placed.has(cam):
		return
	placed[cam] = true
	if depth < 16 and cam.anchor is GeoViewCamera and is_instance_valid(cam.anchor):
		_place(cam.anchor, placed, depth + 1)
	cam.place()


## A camera counts for tile selection only if it actually renders this frame.
static func _renders(cam: Camera3D) -> bool:
	if not cam.current:
		return false
	if cam is GeoViewCamera and not cam.select_tiles:
		return false
	var viewport := cam.get_viewport()
	if viewport is SubViewport and viewport.render_target_update_mode == SubViewport.UPDATE_DISABLED:
		return false
	return true
