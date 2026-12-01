extends SceneTree
## Headless smoke test: loads a scene with a local tileset and waits until at
## least one tile has been spawned and shown.
##
## Usage (exit code 0 = pass, 1 = fail):
##   godot --headless --path test_project --script res://tests/smoke_local_tileset.gd
##   godot --headless --path test_project --script res://tests/smoke_local_tileset.gd -- --scene=res://scenes/other.tscn --timeout=30

const DEFAULT_SCENE := "res://scenes/local_tileset.tscn"
const DEFAULT_TIMEOUT_S := 20.0

var _scene_path := DEFAULT_SCENE
var _timeout := DEFAULT_TIMEOUT_S
var _elapsed := 0.0
var _tilesets: Array[Node] = []
var _frames := 0


func _initialize() -> void:
	for arg in OS.get_cmdline_user_args():
		if arg.begins_with("--scene="):
			_scene_path = arg.trim_prefix("--scene=")
		elif arg.begins_with("--timeout="):
			_timeout = arg.trim_prefix("--timeout=").to_float()

	if not ClassDB.class_exists("Cesium3DTileset"):
		_fail("GDExtension not loaded (Cesium3DTileset class missing). Build it and run link_addon.py first.")
		return

	var packed: PackedScene = load(_scene_path)
	if packed == null:
		_fail("Could not load scene %s" % _scene_path)
		return
	var scene := packed.instantiate()
	root.add_child(scene)
	_collect_tilesets(scene)
	if _tilesets.is_empty():
		_fail("No Cesium3DTileset found in %s" % _scene_path)
		return
	print("[smoke] Loaded %s with %d tileset(s), waiting up to %.0fs for tiles..." % [_scene_path, _tilesets.size(), _timeout])


func _process(delta: float) -> bool:
	_frames += 1
	_elapsed += delta
	var visible_tiles := 0
	var total_tiles := 0
	for tileset in _tilesets:
		for child in tileset.get_children():
			if child.get_class() == "Cesium3DTile":
				total_tiles += 1
				if (child as Node3D).visible:
					visible_tiles += 1

	if visible_tiles > 0:
		print("[smoke] PASS: %d visible / %d spawned tile(s) after %.2fs (%d frames)" % [visible_tiles, total_tiles, _elapsed, _frames])
		_print_tile_report()
		quit(0)
		return true

	if _elapsed > _timeout:
		_fail("No visible tiles after %.1fs (%d spawned)" % [_elapsed, total_tiles])
		return true
	return false


func _collect_tilesets(node: Node) -> void:
	if node.get_class() == "Cesium3DTileset":
		_tilesets.append(node)
	for child in node.get_children():
		_collect_tilesets(child)


func _print_tile_report() -> void:
	for tileset in _tilesets:
		for child in tileset.get_children():
			if child.get_class() != "Cesium3DTile":
				continue
			var tile := child as MeshInstance3D
			var aabb := tile.get_aabb()
			var surfaces := tile.mesh.get_surface_count() if tile.mesh else 0
			print("[smoke]   %s: global_pos=%s surfaces=%d aabb_size=%s up_axis=%s" % [
				tile.name, tile.global_position, surfaces, aabb.size, tile.global_basis.y.normalized()])


func _fail(message: String) -> void:
	push_error("[smoke] FAIL: " + message)
	print("[smoke] FAIL: " + message)
	quit(1)
